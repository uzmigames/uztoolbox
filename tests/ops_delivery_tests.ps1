param([Parameter(Mandatory = $true)][string]$Exe)
# Delivery operation family through the generic 'op' CLI and the HTTP job service: delivery.consolidate on three tube
# pieces (body, a staff placed by a rigid move, a hair tube with a MASK double-sided material) weighted by rig.weights
# over one skeleton. Checks the combined SKM_ file (merged and separate material sections, delivery-size textures, the
# socket node under its joint), the LOD file, the UCX_ collision files, the lineage file, unchanged sources, CLI and
# job report equality, and refusals (path escape, foreign weights, bad LOD ratios, scaled placement, existing output)
# that write nothing.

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

# A GLB written from its JSON and its binary chunk.
function Write-Glb([string]$Target, $Json, [byte[]]$Binary) {
    $text = $Json | ConvertTo-Json -Depth 64 -Compress
    $text = $text.PadRight($text.Length + (4 - [Text.Encoding]::UTF8.GetByteCount($text) % 4) % 4)
    $chunk = [Text.Encoding]::UTF8.GetBytes($text)
    $stream = [IO.MemoryStream]::new()
    foreach ($word in @(0x46546C67, 2, (28 + $chunk.Length + $Binary.Length), $chunk.Length, 0x4E4F534A)) { $stream.Write([BitConverter]::GetBytes([uint32]$word), 0, 4) }
    $stream.Write($chunk, 0, $chunk.Length)
    foreach ($word in @($Binary.Length, 0x004E4942)) { $stream.Write([BitConverter]::GetBytes([uint32]$word), 0, 4) }
    $stream.Write($Binary, 0, $Binary.Length)
    [IO.File]::WriteAllBytes($Target, $stream.ToArray())
}

function Read-GlbBinary([string]$Path) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    $start = 28 + [BitConverter]::ToUInt32($bytes, 12)
    return , [byte[]]$bytes[$start..($start + [BitConverter]::ToUInt32($bytes, $start - 8) - 1)]
}

# A copy of a GLB whose material $Index emits its own base colour image at the given factor.
function Copy-EmissiveGlb([string]$Source, [string]$Target, [int]$Index, $Factor) {
    $json = Read-GlbJson $Source
    $json.materials[$Index].emissiveTexture = @{ index = $json.materials[$Index].pbrMetallicRoughness.baseColorTexture.index }
    $json.materials[$Index].emissiveFactor = @($Factor, $Factor, $Factor)
    Write-Glb $Target $json (Read-GlbBinary $Source)
}

# A copy of a GLB whose embedded 8-bit PNGs are 16-bit PNGs of the same codes (code x 257), as the export stage embeds
# them: the UzPainter build ec92c58a reads past the buffer of an 8-bit PNG and crashes (Creatures/Demons/Abyssal Lasher/
# Docs/analysis/uzengine-cook-20261220/uzpainter-crash.md). The new images follow the old binary chunk, whose bytes stay.
function Copy-SixteenBitGlb([string]$Source, [string]$Target) {
    $json = Read-GlbJson $Source
    [byte[]]$old = Read-GlbBinary $Source
    $binary = [Collections.Generic.List[byte]]::new()
    $binary.AddRange($old)
    foreach ($image in $json.images) {
        $view = $json.bufferViews[$image.bufferView]
        $start = if ($view.Contains('byteOffset')) { [int]$view.byteOffset } else { 0 }
        [byte[]]$data = Convert-PngToSixteen ([byte[]]$old[$start..($start + $view.byteLength - 1)])
        while ($binary.Count % 4) { $binary.Add(0) }
        $json.bufferViews += @{ buffer = 0; byteOffset = $binary.Count; byteLength = $data.Length }
        $image.bufferView = $json.bufferViews.Count - 1
        $binary.AddRange($data)
    }
    while ($binary.Count % 4) { $binary.Add(0) }
    $json.buffers[0].byteLength = $binary.Count
    Write-Glb $Target $json $binary.ToArray()
}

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

# A real PNG (one stored deflate block): $ColorType 0 grey, 2 RGB, 6 RGBA; $Depth 8 or 16; bytes from $Seed, or one
# constant 8-bit $Pixel (one value per channel) when given.
function Write-Png([string]$Path, [int]$Width, [int]$Height, [int]$ColorType, [int]$Depth, [int]$Seed, [int[]]$Pixel = @()) {
    $channels = @{ 0 = 1; 2 = 3; 6 = 4 }[$ColorType]
    $raw = [Collections.Generic.List[byte]]::new()
    for ($y = 0; $y -lt $Height; $y++) {
        $raw.Add(0)
        if ($Pixel.Count -gt 0) {
            for ($x = 0; $x -lt $Width; $x++) {
                for ($c = 0; $c -lt $channels; $c++) {
                    if ($Depth -eq 16) { $raw.Add([byte]$Pixel[$c]); $raw.Add([byte]$Pixel[$c]) } else { $raw.Add([byte]$Pixel[$c]) }
                }
            }
            continue
        }
        for ($i = 0; $i -lt $Width * $channels * $Depth / 8; $i++) { $raw.Add([byte](($Seed + $y * 7 + $i) % 256)) }
    }
    [IO.File]::WriteAllBytes($Path, (Get-PngBytes $Width $Height $ColorType $Depth $raw))
}

# A PNG of the filtered scanlines $raw, stored without compression.
function Get-PngBytes([int]$Width, [int]$Height, [int]$ColorType, [int]$Depth, [Collections.Generic.List[byte]]$raw) {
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
    return , $png.ToArray()
}

# The 16-bit PNG of the codes of an 8-bit one (code x 257: both bytes are the code); a 16-bit PNG is returned as it is.
function Convert-PngToSixteen([byte[]]$Png) {
    if ($Png[24] -eq 16) { return , $Png }
    $width = [int]$Png[18] * 256 + $Png[19]; $height = [int]$Png[22] * 256 + $Png[23]
    $channels = @{ 0 = 1; 2 = 3; 6 = 4 }[[int]$Png[25]]
    if ($Png[24] -ne 8 -or $null -eq $channels -or $Png[28] -ne 0) { throw 'an 8-bit grey, RGB or RGBA PNG without interlace is expected' }
    $packed = [IO.MemoryStream]::new()
    for ($at = 8; $at -lt $Png.Length; $at += 12 + $length) {
        $length = ([int]$Png[$at] -shl 24) + ([int]$Png[$at + 1] -shl 16) + ([int]$Png[$at + 2] -shl 8) + $Png[$at + 3]
        if ([Text.Encoding]::ASCII.GetString($Png, $at + 4, 4) -eq 'IDAT') { $packed.Write($Png, $at + 8, $length) }
    }
    $packed.Position = 0
    $lines = [IO.MemoryStream]::new()
    [IO.Compression.ZLibStream]::new($packed, [IO.Compression.CompressionMode]::Decompress).CopyTo($lines)
    $lines = $lines.ToArray()
    $stride = $width * $channels
    $above = [int[]]::new($stride)
    $raw = [Collections.Generic.List[byte]]::new()
    for ($y = 0; $y -lt $height; $y++) {
        $filter = $lines[$y * ($stride + 1)]
        $row = [int[]]::new($stride)
        $raw.Add(0)
        for ($x = 0; $x -lt $stride; $x++) {
            $a = if ($x -ge $channels) { $row[$x - $channels] } else { 0 }
            $c = if ($x -ge $channels) { $above[$x - $channels] } else { 0 }
            $b = $above[$x]
            $guess = switch ($filter) {
                0 { 0 } 1 { $a } 2 { $b } 3 { ($a + $b) -shr 1 }
                4 { $p = $a + $b - $c; $pa = [Math]::Abs($p - $a); $pb = [Math]::Abs($p - $b); $pc = [Math]::Abs($p - $c)
                    if ($pa -le $pb -and $pa -le $pc) { $a } elseif ($pb -le $pc) { $b } else { $c } }
            }
            $row[$x] = ($lines[$y * ($stride + 1) + 1 + $x] + $guess) -band 0xFF
            $raw.Add([byte]$row[$x]); $raw.Add([byte]$row[$x])
        }
        $above = $row
    }
    return Get-PngBytes $width $height $Png[25] 16 $raw
}

function Translate([double]$X) { return @(1, 0, 0, $X, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1) }

function Material([string]$Name, [hashtable]$Override = @{}) {
    $m = [ordered]@{ domain = 0; name = $Name; base_color = 'tex/T_Body_BC.png'; normal = 'tex/T_Body_N.png';
        orm = 'tex/T_Body_ORM.png'; metallic_factor = 0; roughness_factor = 0.75; alpha_mode = 'OPAQUE'; double_sided = $false }
    foreach ($key in $Override.Keys) {
        if ($null -eq $Override[$key]) { $m.Remove($key) } else { $m[$key] = $Override[$key] }
    }
    return $m
}

function Delivery([string]$Name, [hashtable]$Override = @{}) {
    $d = [ordered]@{ schema = 'uzasset.delivery-manifest/1'; name = 'Fixture'; z_up = $false; skeleton = 'skeleton.json'
        pieces = @(
            [ordered]@{ name = 'body'; mesh = 'body.glb'; weights = 'w-body.json'; materials = @((Material 'MI_Body')) },
            [ordered]@{ name = 'staff'; mesh = 'staff.glb'; weights = 'w-staff.json'; placement = (Translate 0.5);
                materials = @((Material 'MI_Body')) },
            [ordered]@{ name = 'hair'; mesh = 'hair.glb'; weights = 'w-hair.json'; placement = (Translate -0.5);
                materials = @((Material 'MI_Hair' @{ base_color = 'tex/T_Hair_BC.png'; normal = $null; orm = $null;
                    alpha_mode = 'MASK'; alpha_cutoff = 0.4; double_sided = $true })) })
        sockets = @([ordered]@{ name = 'grip_r'; bone = 'upper'; transform = @(1, 0, 0, 0.2, 0, 1, 0, 0.75, 0, 0, 1, 0, 0, 0, 0, 1) })
        collision = @([ordered]@{ name = 'torso'; pieces = @('body'); bone = 'lower' },
            [ordered]@{ name = 'staff'; pieces = @('staff'); bone = 'upper' })
        lod_ratios = @(1.0, 0.5)
        textures = [ordered]@{ max_side = 8; normal_bit_depth = 8; orm_bit_depth = 8 } }
    foreach ($key in $Override.Keys) { $d[$key] = $Override[$key] }
    if ($Override.ContainsKey('pieces')) { $d.collision = @([ordered]@{ name = 'torso'; pieces = @('body'); bone = 'lower' }) }
    return Write-Json $Name $d
}

function Root-Hashes {
    $map = @{}
    foreach ($f in Get-ChildItem -LiteralPath $ctx.Root -Recurse -File) { $map[$f.FullName] = Hash $f.FullName }
    return $map
}

try {
    [IO.Directory]::CreateDirectory($ctx.Root) | Out-Null
    $tex = Join-Path $ctx.Root 'tex'
    [IO.Directory]::CreateDirectory($tex) | Out-Null
    Write-Tube (Join-Path $ctx.Root 'body.glb') 'Body'
    Write-Tube (Join-Path $ctx.Root 'staff.glb') 'Staff'
    Write-Tube (Join-Path $ctx.Root 'hair.glb') 'Hair'
    $null = Write-Json 'skeleton.json' ([ordered]@{ schema = 'uzasset.skeleton/1'; units = 'm'; bones = @(
        (Bone 'lower' -1 0.0 0.5), (Bone 'upper' 0 0.5 1.0)) })
    Weights 'body.glb' 'skeleton.json' 'w-body.json'
    Weights 'staff.glb' 'skeleton.json' 'w-staff.json'
    Weights 'hair.glb' 'skeleton.json' 'w-hair.json'
    Write-Png (Join-Path $tex 'T_Body_BC.png') 16 16 2 8 10
    Write-Png (Join-Path $tex 'T_Body_N.png') 16 16 2 16 20
    Write-Png (Join-Path $tex 'T_Body_ORM.png') 16 16 2 8 30
    Write-Png (Join-Path $tex 'T_Hair_BC.png') 16 16 6 8 40
    $null = Delivery 'delivery.json'
    $before = Root-Hashes

    $dir = Join-Path $work 'deliver'
    Check ((Op 'delivery.consolidate' @{ manifest = 'delivery.json' } @('--output-dir', $dir)) -eq 0) 'delivery.consolidate passes'
    $r = Read-Json (Join-Path $dir 'report.json')
    $expected = 'SKM_Fixture.glb,SKM_Fixture_LOD1.glb,UCX_SKM_Fixture_00.glb,UCX_SKM_Fixture_01.glb,SKM_Fixture.lineage.json'
    Check ((@($r.files) -join ',') -eq $expected) "files reported ($(@($r.files) -join ','))"
    foreach ($f in $r.files) { Check (Test-Path -LiteralPath (Join-Path $dir $f)) "$f written" }
    Check ($r.diagnostics_pass -and $r.delivery.skin.ok -and $r.delivery.materials_ok) 'delivery verified'
    Check ($r.delivery.sha256 -eq (Hash (Join-Path $dir 'SKM_Fixture.glb'))) 'report names the delivery hash'
    Check (@($r.summary.pieces).Count -eq 3 -and $r.summary.pieces[2].first_triangle -eq 960 -and $r.summary.triangles -eq 1440) 'three pieces appended in order'
    Check ($r.summary.positions -eq 756) "no weld across pieces (3 x 252 positions; $($r.summary.positions))"
    Check (@($r.summary.materials).Count -eq 2 -and (@($r.summary.materials[0].sources) -join ',') -eq 'body/0,staff/0' -and
        $r.summary.materials[1].alpha_mode -eq 'MASK' -and $r.summary.materials[1].double_sided) 'body and staff merge; hair is its own MASK section'
    Check ($r.summary.materials[0].delivery_textures.base_color.width -eq 8 -and $r.summary.materials[0].delivery_textures.normal.bit_depth -eq 8) 'textures delivered at 8 px, normal 8-bit'
    $gltf = Read-GlbJson (Join-Path $dir 'SKM_Fixture.glb')
    Check (@($gltf.meshes).Count -eq 1 -and @($gltf.meshes[0].primitives).Count -eq 2 -and @($gltf.materials).Count -eq 2) 'one combined mesh, two sections'
    Check ($gltf.materials[1].alphaMode -eq 'MASK' -and $gltf.materials[1].doubleSided -and [Math]::Abs($gltf.materials[1].alphaCutoff - 0.4) -lt 1e-6) 'hair section MASK double-sided'
    $socketIndex = [array]::IndexOf([object[]]@($gltf.nodes | ForEach-Object { if ($_.ContainsKey('name')) { $_.name } else { '' } }), 'grip_r')
    $socket = $gltf.nodes[$socketIndex]
    $upperIndex = $gltf.skins[0].joints[1]
    Check ($socketIndex -ge 0 -and (@($gltf.nodes[$upperIndex].children) -contains $socketIndex)) 'socket node under the upper joint'
    Check ([Math]::Abs($socket.translation[0] - 0.2) -lt 1e-6 -and [Math]::Abs($socket.translation[1] - 0.25) -lt 1e-6) 'socket local translation relative to its joint'
    Check ($r.delivery.sockets[0].max_world_error -le 1e-5) 'socket world verified'
    Check (@($r.lods).Count -eq 1 -and $r.lods[0].triangles -lt 1440 -and $r.lods[0].skin.ok) "LOD1 simplified and verified ($($r.lods[0].triangles))"
    Check (@($r.collision).Count -eq 2 -and $r.collision[1].mesh -eq 'UCX_SKM_Fixture_01' -and
        [Math]::Abs($r.collision[1].box_min[0] - 0.4) -lt 1e-6) 'collision boxes per part, staff box placed'
    Check ((Read-GlbJson (Join-Path $dir 'UCX_SKM_Fixture_00.glb')).meshes[0].name -eq 'UCX_SKM_Fixture_00') 'UCX mesh name'
    $lineage = Read-Json (Join-Path $dir 'SKM_Fixture.lineage.json')
    Check ($lineage.schema -eq 'uzasset.delivery-lineage/1' -and $lineage.lineage_sha256 -eq $r.summary.lineage_sha256 -and
        $lineage.pieces[0].source_sha256 -eq (Hash (Join-Path $ctx.Root 'body.glb'))) 'lineage file binds the piece sources'
    $after = Root-Hashes
    $same = $before.Count -eq $after.Count
    foreach ($k in $before.Keys) { $same = $same -and $after[$k] -eq $before[$k] }
    Check $same 'sources unchanged'

    # A declared atlas packs the body and a compatible staff section into one material; the MASK hair stays apart.
    Write-Png (Join-Path $tex 'T_Staff_BC.png') 16 16 2 8 50
    Write-Png (Join-Path $tex 'T_Staff_N.png') 16 16 2 16 60
    Write-Png (Join-Path $tex 'T_Staff_ORM.png') 16 16 2 8 70
    $staffMaterial = Material 'MI_Staff' @{ base_color = 'tex/T_Staff_BC.png'; normal = 'tex/T_Staff_N.png'; orm = 'tex/T_Staff_ORM.png' }
    $atlasPieces = @(
        [ordered]@{ name = 'body'; mesh = 'body.glb'; weights = 'w-body.json'; materials = @((Material 'MI_Body')) },
        [ordered]@{ name = 'staff'; mesh = 'staff.glb'; weights = 'w-staff.json'; placement = (Translate 0.5); materials = @($staffMaterial) },
        [ordered]@{ name = 'hair'; mesh = 'hair.glb'; weights = 'w-hair.json'; placement = (Translate -0.5);
            materials = @((Material 'MI_Hair' @{ base_color = 'tex/T_Hair_BC.png'; normal = $null; orm = $null;
                alpha_mode = 'MASK'; alpha_cutoff = 0.4; double_sided = $true })) })
    $null = Delivery 'delivery-atlas.json' @{ pieces = $atlasPieces
        atlas = @([ordered]@{ name = 'MI_Creature'; materials = @('MI_Body', 'MI_Staff'); min_border_texels = 0 }) }
    $atlasDir = Join-Path $work 'deliver-atlas'
    Check ((Op 'delivery.consolidate' @{ manifest = 'delivery-atlas.json' } @('--output-dir', $atlasDir)) -eq 0) 'atlas delivery passes'
    $ar = Read-Json (Join-Path $atlasDir 'report.json')
    Check ($ar.diagnostics_pass -and @($ar.summary.materials).Count -eq 3 -and @($ar.atlas).Count -eq 1 -and
        @($ar.atlas[0].placements).Count -eq 2 -and $ar.atlas[0].placements[1].tile[0] -eq 1) 'atlas placements reported'
    $ag = Read-GlbJson (Join-Path $atlasDir 'SKM_Fixture.glb')
    Check (@($ag.materials).Count -eq 2 -and $ag.materials[0].name -eq 'MI_Creature' -and $ag.materials[1].alphaMode -eq 'MASK' -and
        @($ag.meshes[0].primitives).Count -eq 2) 'atlas section plus the MASK hair section in the file'
    Check ($ar.lods[0].skin.ok -and $ar.lods[0].materials_ok) 'atlased LOD verified'
    $null = Delivery 'refuse-atlas-mask.json' @{ atlas = @([ordered]@{ name = 'MI_Mixed'; materials = @('MI_Body', 'MI_Hair'); min_border_texels = 0 }) }
    $mixedDir = Join-Path $work 'refuse-atlas-mask'
    Check ((Op 'delivery.consolidate' @{ manifest = 'refuse-atlas-mask.json' } @('--output-dir', $mixedDir)) -eq 1 -and
        -not (Test-Path -LiteralPath $mixedDir)) 'atlas of an opaque and a MASK section refused, nothing written'
    $null = Delivery 'refuse-atlas-border.json' @{ pieces = $atlasPieces; atlas = @([ordered]@{ name = 'MI_Creature'; materials = @('MI_Body', 'MI_Staff') }) }
    $borderDir = Join-Path $work 'refuse-atlas-border'
    Check ((Op 'delivery.consolidate' @{ manifest = 'refuse-atlas-border.json' } @('--output-dir', $borderDir)) -eq 1 -and
        -not (Test-Path -LiteralPath $borderDir)) 'edge-touching UVs refused at the default atlas border'

    # Refusals write nothing.
    $refusals = [ordered]@{
        'escape' = @{ pieces = @([ordered]@{ name = 'body'; mesh = 'body.glb'; weights = 'w-body.json';
            materials = @((Material 'MI_Body' @{ orm = '../outside.png' })) }) }
        'foreign' = @{ pieces = @([ordered]@{ name = 'body'; mesh = 'body.glb'; weights = 'w-staff.json'; materials = @((Material 'MI_Body')) }) }
        'lods' = @{ lod_ratios = @(0.5, 0.25) }
        'scaled' = @{ pieces = @([ordered]@{ name = 'body'; mesh = 'body.glb'; weights = 'w-body.json';
            placement = @(2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1); materials = @((Material 'MI_Body')) }) }
    }
    foreach ($name in $refusals.Keys) {
        $null = Delivery "refuse-$name.json" $refusals[$name]
        $out = Join-Path $work "refuse-$name"
        Check ((Op 'delivery.consolidate' @{ manifest = "refuse-$name.json" } @('--output-dir', $out)) -eq 1) "$name refused"
        Check (-not (Test-Path -LiteralPath $out)) "$name wrote nothing"
    }
    Check ((Op 'delivery.consolidate' @{ manifest = 'delivery.json' } @('--output-dir', $dir)) -eq 1) 'existing output directory refused'

    # UzEngine set of a delivery (delivery.cook_uzengine): the mesh and the skeleton are written and read back by the
    # engine's rules in every run. The textures are cooked by UzPainter only when UZASSET_UZPAINTER_EXE names its
    # executable (a copied package; the cook is reported as not run otherwise), and the engine headers are checked
    # for drift when UZASSET_UZENGINE_RUNTIME names the engine's runtime folder. Neither is a fabricated pass.
    Write-Png (Join-Path $tex 'T_Flat_N.png') 16 16 2 8 0 @(128, 128, 255)
    Write-Png (Join-Path $tex 'T_Flat_ORM.png') 16 16 2 8 0 @(255, 128, 0)
    $cookPieces = @(
        [ordered]@{ name = 'body'; mesh = 'body.glb'; weights = 'w-body.json'; materials = @((Material 'MI_Body' @{ normal = 'tex/T_Flat_N.png'; orm = 'tex/T_Flat_ORM.png' })) },
        [ordered]@{ name = 'hair'; mesh = 'hair.glb'; weights = 'w-hair.json'; placement = (Translate -0.5);
            materials = @((Material 'MI_Hair' @{ base_color = 'tex/T_Hair_BC.png'; normal = 'tex/T_Flat_N.png'; orm = 'tex/T_Flat_ORM.png';
                alpha_mode = 'MASK'; alpha_cutoff = 0.4; double_sided = $true })) })
    $null = Delivery 'delivery-cook.json' @{ pieces = $cookPieces }
    $cookSrc = Join-Path $work 'deliver-cook'
    Check ((Op 'delivery.consolidate' @{ manifest = 'delivery-cook.json' } @('--output-dir', $cookSrc)) -eq 0) 'cook delivery source passes'
    $cookGlb = Read-GlbJson (Join-Path $cookSrc 'SKM_Fixture.glb')
    Check ($cookGlb.skins[0].name -eq 'SK_Fixture') 'the delivery skin is named SK_<name>'
    Copy-SixteenBitGlb (Join-Path $cookSrc 'SKM_Fixture.glb') (Join-Path $ctx.Root 'SKM_Fixture.glb')
    $cookGlb = Read-GlbJson (Join-Path $ctx.Root 'SKM_Fixture.glb')
    [byte[]]$cookBinary = Read-GlbBinary (Join-Path $ctx.Root 'SKM_Fixture.glb')
    [byte[]]$cookBefore = Read-GlbBinary (Join-Path $cookSrc 'SKM_Fixture.glb')
    Check (@($cookGlb.images | Where-Object { $cookBinary[$cookGlb.bufferViews[$_.bufferView].byteOffset + 24] -ne 16 }).Count -eq 0 -and
        [Linq.Enumerable]::SequenceEqual($cookBefore, [byte[]]$cookBinary[0..($cookBefore.Length - 1)])) `
        'the cook input embeds 16-bit PNGs; its mesh and skin bytes are the delivery''s'
    $uzpainter = $env:UZASSET_UZPAINTER_EXE
    $engineDir = $env:UZASSET_UZENGINE_RUNTIME
    $cookDoc = [ordered]@{ schema = 'uzasset.uzengine-cook/1'; textures = [bool]$uzpainter }
    if ($uzpainter) { $cookDoc.uzpainter_exe = $uzpainter }
    if ($engineDir) { $cookDoc.engine_dir = $engineDir }
    $null = Write-Json 'cook.json' $cookDoc
    $cookDir = Join-Path $work 'cook'
    $cookExit = Op 'delivery.cook_uzengine' @{ mesh = 'SKM_Fixture.glb'; cook = 'cook.json' } @('--output-dir', $cookDir)
    $cr = Read-Json (Join-Path $cookDir 'report.json')
    Check ($cr.mesh.reread_ok -and $cr.mesh.skinned -and $cr.mesh.vertex_stride -eq 56 -and $cr.mesh.submeshes -eq 2 -and $cr.mesh.triangles -eq 960) `
        "uzmesh written and read back ($($cr.mesh.vertices) vertices, $($cr.mesh.submeshes) submeshes, $($cr.mesh.triangles) triangles)"
    Check ($cr.mesh.weights.max_influences_seen -ge 1 -and $cr.mesh.weights.max_quantisation_error -le (0.5 / 255.0)) 'weights quantised within half a step'
    Check ($cr.skeleton.reread_ok -and $cr.skeleton.bones -eq 2 -and $cr.skeleton.file -eq 'SK_Fixture.uzskel' -and $cr.mesh.skeleton_path -eq 'SK_Fixture.uzskel') 'uzskel written and read back'
    $uzmesh = [IO.File]::ReadAllBytes((Join-Path $cookDir 'SKM_Fixture.uzmesh'))
    Check ([BitConverter]::ToUInt32($uzmesh, 0) -eq 0x534D5A55 -and [BitConverter]::ToUInt32($uzmesh, 4) -eq 2 -and [BitConverter]::ToUInt32($uzmesh, 8) -eq 1 -and
        [BitConverter]::ToUInt32($uzmesh, 28) -eq 56 -and ([BitConverter]::ToUInt32($uzmesh, 36) % 64) -eq 0 -and ([BitConverter]::ToUInt32($uzmesh, 40) % 64) -eq 0) `
        'UZMS v2 header: skinned flag, stride 56, 64-byte aligned data'
    Check ($cr.mesh.sha256 -eq (Hash (Join-Path $cookDir 'SKM_Fixture.uzmesh'))) 'report names the uzmesh hash'
    $uzskel = [IO.File]::ReadAllBytes((Join-Path $cookDir 'SK_Fixture.uzskel'))
    Check ([BitConverter]::ToUInt32($uzskel, 0) -eq 0x4B535A55 -and [BitConverter]::ToUInt32($uzskel, 4) -eq 1 -and [BitConverter]::ToUInt32($uzskel, 8) -eq 2) 'UZSK v1 header with two bones'
    Check ($cr.skeleton.bone_table[1].parent -eq 0 -and [Math]::Abs($cr.skeleton.bone_table[1].translation_cm[2] - 50.0) -lt 1e-3) 'upper bone 50 cm above its parent along the engine Z axis'
    Check ($cr.mesh.skin_source.posed_joints -eq 0 -and $cr.mesh.skin_source.bind_preservation.max_translation_error_cm -le 1e-3 -and
        $cr.mesh.skin_source.bind_source -like 'inverse of each joint*') 'bind taken from the inverse bind matrices and proven preserved'
    Check ($cr.engine_contract.commit -eq 'bb5b55656ea16dd25700ca66701245da6673df59' -and @($cr.engine_contract.pins).Count -eq 4) 'engine contract pins reported'
    Check ($cr.coordinate_contract.engine_frame -like '*X = z, Y = -x, Z = y*' -and $cr.coordinate_contract.units -like 'centimetres*') 'coordinate contract stated'
    if ($engineDir) {
        Check ($cr.engine_contract.checked -and -not $cr.engine_contract.drift -and @($cr.engine_contract.headers | Where-Object { $_.matches }).Count -eq 4) "engine headers match the pins ($engineDir)"
    } else { Write-Output 'engine header drift check: not run (UZASSET_UZENGINE_RUNTIME not set)' }
    if ($uzpainter) {
        Check ($cookExit -eq 0 -and $cr.diagnostics_pass -and $cr.textures.ok) "cook passes with UzPainter (exit $cookExit)"
        Check ($cr.textures.cooker.sha256 -eq (Hash $uzpainter)) 'cooker executable hash recorded'
        foreach ($m in $cr.textures.materials) {
            Check ($m.cook.verified -and @($m.cook.files | Where-Object { $_.format -eq 'uztexture' -and $_.verified }).Count -eq 4 -and
                @($m.cook.files | Where-Object { $_.format -eq 'uzmat' -and $_.verified }).Count -eq 1) "$($m.name): four textures and one material cooked and verified"
            foreach ($f in $m.cook.files) {
                Check ($f.sha256 -eq @($f.receipt.sha256)[0]) "$($f.path) sha256 is the cook receipt's"
                $shipped = if ($f.format -eq 'uzmat') { $f.final_sha256 } else { $f.sha256 }
                Check ((Hash (Join-Path $cookDir $f.path)) -eq $shipped) "$($f.path) on disk is the file the report ships"
            }
        }
        # Panel 2026-11-02 option B: the delivery's two-sidedness and MASK cutoff on UzPainter's graph, nothing else.
        $hairContract = @($cr.textures.materials | Where-Object { $_.name -eq 'MI_Hair' })[0].uzmat_contract
        $bodyContract = @($cr.textures.materials | Where-Object { $_.name -eq 'MI_Body' })[0].uzmat_contract
        Check ($hairContract.ok -and $hairContract.uzpainter.twoSided -eq $false -and $hairContract.delivery.double_sided -and
            [Math]::Abs($hairContract.delivery.alpha_cutoff - 0.4) -lt 1e-12 -and
            (@($hairContract.changed) -join ',') -eq '/expressions/0/floatParams,/twoSided' -and
            $hairContract.final_sha256 -ne $hairContract.uzpainter_sha256) 'the hair card graph derives twoSided and its cutoff from the delivery'
        $hairGraph = Read-Json (Join-Path $cookDir 'MI_Hair.uzmat')
        $hairOut = @($hairGraph.expressions | Where-Object { $_.type -eq 'PBROutput' })[0]
        Check ($hairGraph.twoSided -eq $true -and [Math]::Abs($hairOut.floatParams.alphaClipThreshold - 0.4) -lt 1e-12 -and $hairGraph.blendMode -eq 'Masked') `
            'MI_Hair.uzmat on disk: two-sided, Masked, alphaClipThreshold 0.4'
        Check ($bodyContract.ok -and @($bodyContract.changed).Count -eq 0 -and $bodyContract.final_sha256 -eq $bodyContract.uzpainter_sha256 -and
            -not (Read-Json (Join-Path $cookDir 'MI_Body.uzmat')).twoSided) 'the opaque one-sided body keeps UzPainter''s graph bytes'
        Check ((@($cr.files) -contains 'MI_Body.uzmat') -and (@($cr.files) -contains 'MI_Hair_normal.uztexture') -and (@($cr.files) -contains 'MI_Body_albedo.uztexture')) 'engine texture files listed'
        $hair = @($cr.textures.materials | Where-Object { $_.name -eq 'MI_Hair' })[0]
        $hairMat = @($hair.cook.files | Where-Object { $_.format -eq 'uzmat' })[0]
        Check ($hairMat.receipt.uzmat.blend -eq 'Masked') 'the MASK hair card cooks as a Masked material'
        $bodyTex = @(@($cr.textures.materials | Where-Object { $_.name -eq 'MI_Body' })[0].cook.files | Where-Object { $_.path -eq 'MI_Body_normal.uztexture' })[0]
        Check ($bodyTex.receipt.uztexture.format -eq 'BC5' -and -not $bodyTex.receipt.uztexture.srgb) 'the normal map is BC5 linear'
        $uztx = [IO.File]::ReadAllBytes((Join-Path $cookDir 'MI_Body_albedo.uztexture'))
        Check ([BitConverter]::ToUInt32($uztx, 0) -eq 0x5A585455 -and [BitConverter]::ToUInt32($uztx, 4) -eq 1 -and [BitConverter]::ToUInt32($uztx, 8) -eq 8 -and ([BitConverter]::ToUInt32($uztx, 24) -band 1) -eq 1) 'UZTX v1 albedo: 8 px, sRGB flag'
        # A material without normal and ORM cannot be cooked: the body (flat normal) still cooks, the hair is refused
        # and the run fails.
        $partialPieces = @(
            $cookPieces[0],
            [ordered]@{ name = 'hair'; mesh = 'hair.glb'; weights = 'w-hair.json'; placement = (Translate -0.5);
                materials = @((Material 'MI_Hair' @{ base_color = 'tex/T_Hair_BC.png'; normal = $null; orm = $null;
                    alpha_mode = 'MASK'; alpha_cutoff = 0.4; double_sided = $true })) })
        $null = Delivery 'delivery-partial.json' @{ pieces = $partialPieces }
        $partialSrc = Join-Path $work 'deliver-partial'
        Check ((Op 'delivery.consolidate' @{ manifest = 'delivery-partial.json' } @('--output-dir', $partialSrc)) -eq 0) 'partial-cook delivery source passes'
        Copy-SixteenBitGlb (Join-Path $partialSrc 'SKM_Fixture.glb') (Join-Path $ctx.Root 'SKM_NoNormal.glb')
        $partial = Join-Path $work 'cook-partial'
        $partialExit = Op 'delivery.cook_uzengine' @{ mesh = 'SKM_NoNormal.glb'; cook = 'cook.json' } @('--output-dir', $partial)
        $pr = Read-Json (Join-Path $partial 'report.json')
        $partialHair = @($pr.textures.materials | Where-Object { $_.name -eq 'MI_Hair' })[0]
        $partialBody = @($pr.textures.materials | Where-Object { $_.name -eq 'MI_Body' })[0]
        Check ($partialExit -eq 2 -and -not $pr.diagnostics_pass -and $pr.mesh.reread_ok -and ($partialHair.cook -like 'refused*') -and $partialBody.cook.verified) `
            "a material without normal and ORM is refused for the cook; the mesh and the other material still verify; the run fails (exit $partialExit)"
    } else {
        Check ($cookExit -eq 0 -and $cr.diagnostics_pass -and $cr.textures.cooker -eq 'not run' -and -not $cr.textures.requested -and $cr.textures.ok -eq 'not requested' -and
            ($cr.textures.materials[0].cook -like 'not run*')) "cook without a cooker: mesh and skeleton only, textures reported not run (exit $cookExit)"
        Write-Output 'UzPainter texture cook: not run (UZASSET_UZPAINTER_EXE not set)'
    }
    # An emissive texture at factor 1 is cooked as given; factor 0 emits nothing (the black emissive); another factor
    # cannot be cooked and is refused.
    $bodyIndex = [Array]::IndexOf(@($cookGlb.materials | ForEach-Object { $_.name }), 'MI_Body')
    foreach ($factor in @(1, 0, 0.5)) {
        Copy-EmissiveGlb (Join-Path $ctx.Root 'SKM_Fixture.glb') (Join-Path $ctx.Root "SKM_Emissive$factor.glb") $bodyIndex $factor
        $emissiveDir = Join-Path $work "cook-emissive$factor"
        $emissiveExit = Op 'delivery.cook_uzengine' @{ mesh = "SKM_Emissive$factor.glb"; cook = 'cook.json' } @('--output-dir', $emissiveDir)
        $eb = @((Read-Json (Join-Path $emissiveDir 'report.json')).textures.materials | Where-Object { $_.name -eq 'MI_Body' })[0]
        $carried = $eb.embedded_images.PSObject.Properties.Name -contains 'emissive' -or ($eb.embedded_images -is [Collections.IDictionary] -and $eb.embedded_images.Contains('emissive'))
        Check ($carried -eq ($factor -eq 1)) "emissive factor ${factor}: the embedded emissive is carried only at factor 1"
        if ($carried) { Check ($eb.embedded_images.emissive.sha256 -eq $eb.embedded_images.base_color.sha256) 'the embedded emissive image is the bound one' }
        if ($uzpainter -and $factor -eq 0.5) {
            Check ($emissiveExit -eq 2 -and $eb.cook -like 'refused: the emissive factor*') 'an emissive factor the cook cannot apply is refused'
        } elseif ($uzpainter) {
            Check ($emissiveExit -eq 0 -and $eb.cook.verified) "emissive factor ${factor}: the material cooks"
            $given = @($eb.cook.receipt.inputs | Where-Object { $_.map -eq 'emissive' })[0]
            $emissiveFile = Hash (Join-Path $emissiveDir 'MI_Body_emissive.uztexture')
            if ($factor -eq 1) {
                Check ($given.sha256 -eq $eb.embedded_images.emissive.sha256 -and $emissiveFile -ne (Hash (Join-Path $cookDir 'MI_Body_emissive.uztexture'))) 'UzPainter cooked the embedded emissive, not its black one'
            } else { Check ($emissiveFile -eq (Hash (Join-Path $cookDir 'MI_Body_emissive.uztexture'))) 'factor 0 keeps the black emissive' }
        }
    }
    # The FBX bridge (panel decision Q1 A): the textured SKM through the project's proven Blender FBX export and back,
    # compared in world metres. Runs only when UZASSET_BLENDER_EXE names a Blender executable (headless, -b).
    $blender = $env:UZASSET_BLENDER_EXE
    if ($blender) {
        $fbxOut = Join-Path $work 'fbx-bridge'
        $script = Join-Path $PSScriptRoot 'fbx_bridge_check_blender.py'
        $info = [Diagnostics.ProcessStartInfo]::new()
        $info.FileName = $blender
        $info.UseShellExecute = $false
        $info.CreateNoWindow = $true
        $info.RedirectStandardOutput = $true
        $info.RedirectStandardError = $true
        foreach ($arg in @('-b', '--factory-startup', '--python', $script, '--', '--glb', (Join-Path $ctx.Root 'SKM_Fixture.glb'), '--out', $fbxOut)) { $info.ArgumentList.Add($arg) }
        $proc = [Diagnostics.Process]::Start($info)
        $stdout = $proc.StandardOutput.ReadToEndAsync(); $stderr = $proc.StandardError.ReadToEndAsync()
        Check ($proc.WaitForExit(300000)) 'Blender FBX bridge finishes within 5 minutes'
        $bridge = Read-Json (Join-Path $fbxOut 'fbx-bridge-report.json')
        Check ($proc.ExitCode -eq 0 -and $bridge.status -eq 'pass') "FBX bridge round trip passes (blender $($bridge.blender); failures: $(@($bridge.failures) -join '; '); objects: $(@($bridge.objects_after_glb_import) -join ',') -> $(@($bridge.objects_after_fbx_import) -join ','))"
        Write-Output "FBX bridge: blender $($bridge.blender), $($bridge.fbx.bytes) bytes, measures $($bridge.measures | ConvertTo-Json -Compress), objects $(@($bridge.objects_after_glb_import) -join ',')"
        Check ($bridge.fbx.binary_header -and $bridge.fbx.sha256 -eq (Hash (Join-Path $fbxOut 'SKM_Fixture.fbx')) -and $bridge.source_unchanged) 'binary FBX written, hashed, source GLB unchanged'
        Check ($bridge.measures.vertices -gt 0 -and $bridge.measures.max_position_error_m -le 1e-5 -and $bridge.measures.max_weight_error -le 1e-5 -and $bridge.measures.vertices_without_weights -eq 0) `
            "FBX positions and weights round trip ($($bridge.measures | ConvertTo-Json -Compress))"
        $proc.Dispose()
    } else { Write-Output 'FBX bridge check: not run (UZASSET_BLENDER_EXE not set)' }

    $null = Write-Json 'cook-noexe.json' ([ordered]@{ schema = 'uzasset.uzengine-cook/1'; textures = $true })
    $noexe = Join-Path $work 'cook-noexe'
    Check ((Op 'delivery.cook_uzengine' @{ mesh = 'SKM_Fixture.glb'; cook = 'cook-noexe.json' } @('--output-dir', $noexe)) -eq 1 -and -not (Test-Path -LiteralPath $noexe)) 'textures without a cooker refused, nothing written'
    $null = Write-Json 'cook-bad.json' ([ordered]@{ schema = 'uzasset.uzengine-cook/1'; textures = $false; engine_dir = 7 })
    $badCook = Join-Path $work 'cook-bad'
    Check ((Op 'delivery.cook_uzengine' @{ mesh = 'SKM_Fixture.glb'; cook = 'cook-bad.json' } @('--output-dir', $badCook)) -eq 1 -and -not (Test-Path -LiteralPath $badCook)) 'a malformed cook document refused, nothing written'
    Check ((Op 'delivery.cook_uzengine' @{ mesh = 'SKM_Fixture.glb'; cook = 'cook.json' } @('--output-dir', $cookDir)) -eq 1) 'existing cook output refused'
    $null = Write-Json 'cook-drift.json' ([ordered]@{ schema = 'uzasset.uzengine-cook/1'; textures = $false; engine_dir = (Join-Path $work 'not-an-engine') })
    [IO.Directory]::CreateDirectory((Join-Path $work 'not-an-engine')) | Out-Null
    $driftDir = Join-Path $work 'cook-drift'
    $driftExit = Op 'delivery.cook_uzengine' @{ mesh = 'SKM_Fixture.glb'; cook = 'cook-drift.json' } @('--output-dir', $driftDir)
    $dr = Read-Json (Join-Path $driftDir 'report.json')
    Check ($driftExit -eq 2 -and -not $dr.diagnostics_pass -and $dr.engine_contract.checked -and $dr.engine_contract.drift -and $dr.mesh.reread_ok) 'an engine tree without the pinned headers is reported as drift and fails the run'
    # Optional evidence copy (the work folder is deleted at the end): the cook and bridge reports.
    if ($env:UZASSET_TEST_EVIDENCE_DIR) {
        $evidence = $env:UZASSET_TEST_EVIDENCE_DIR
        [IO.Directory]::CreateDirectory($evidence) | Out-Null
        Copy-Item -LiteralPath (Join-Path $cookDir 'report.json') -Destination (Join-Path $evidence 'cook_uzengine-report.json') -Force
        if ($blender) { Copy-Item -LiteralPath (Join-Path $work 'fbx-bridge/fbx-bridge-report.json') -Destination (Join-Path $evidence 'fbx-bridge-report.json') -Force }
    }

    # The job service runs the same operation on its snapshot of the manifest tree.
    $server = Start-Service
    $entry = @((Request GET '/v1/operations').Json.operations | Where-Object { $_.name -eq 'delivery.consolidate' })[0]
    Check ($null -ne $entry -and (@($entry.source_kinds) -join ',') -eq 'json' -and $entry.writes_outputs) 'registry declares delivery.consolidate'
    $accepted = Request POST '/v1/jobs' (Source-Body 'delivery.consolidate' 'delivery-1' @{ manifest = 'delivery.json' })
    Check ($accepted.Status -eq 202) 'delivery job accepted'
    $done = Wait-Job $accepted.Json.id
    Check ($done.state -eq 'succeeded') "delivery job succeeds ($($done | ConvertTo-Json -Depth 8 -Compress))"
    $jobReport = (Request GET "/v1/jobs/$($accepted.Json.id)/report").Json
    Check ((Comparable $jobReport) -ceq (Comparable $r)) 'job report equals the CLI report'
    $jobGlb = @($done.outputs | Where-Object { $_.name -eq 'SKM_Fixture.glb' })[0]
    Check ($null -ne $jobGlb -and $jobGlb.sha256 -eq (Hash (Join-Path $dir 'SKM_Fixture.glb'))) 'job SKM_Fixture.glb equals the CLI bytes'
    $bad = Request POST '/v1/jobs' (Source-Body 'delivery.consolidate' 'delivery-bad' @{ manifest = 'refuse-escape.json' })
    Check ($bad.Status -ge 400 -or (Wait-Job $bad.Json.id).state -eq 'failed') 'job with an escaping image path refused'
    Write-Output "Delivery operation checks passed: $($ctx.Count)"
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
