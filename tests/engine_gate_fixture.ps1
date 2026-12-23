param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [Parameter(Mandatory = $true)][string]$Out,
    [Parameter(Mandatory = $true)][string]$Blender,
    [string]$Name = 'ToolboxFixture'
)
# Engine-gate fixture (phase26 1.4): a synthetic Toolbox delivery for the engine import checks, built with the Toolbox
# itself and the panel-chosen FBX bridge, kept on disk (nothing is deleted).
#   <Out>/src/        two tubes (body opaque, hair MASK), a root/lower/upper skeleton (Blender Z-up, root unweighted at
#                     the origin as the engine check requires), rig.weights, PNG maps per engine texture set
#   <Out>/deliver/    delivery.consolidate output: SKM_<Name>.glb (skin SK_<Name>, sections Body and Hair)
#   <Out>/export/     SKM_<Name>.fbx and skm_rest.json (fbx_bridge_check_blender.py --engine-layout), fbx-bridge-report.json
#   <Out>/src/maps/   <Set>_<Channel>.png for the Unreal import (BaseColor, Normal, ORM; Opacity for the MASK set)
#   <Out>/fixture.json  the file list with SHA-256 and the expected engine-side facts
# Exit 0 when every step and the bridge round trip pass.

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
if (Test-Path -LiteralPath $Out) { throw "fixture folder must be new: $Out" }
# Manifest paths are relative to the manifest and never leave its folder: the engine maps live under src/maps.
$src = Join-Path $Out 'src'; $maps = Join-Path $src 'maps'
[IO.Directory]::CreateDirectory($maps) | Out-Null

function Hash([string]$Path) { return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }
function Write-Json([string]$Path, $Value) { [IO.File]::WriteAllText($Path, ($Value | ConvertTo-Json -Depth 20), [Text.UTF8Encoding]::new($false)); return $Path }

function Run-Op([string[]]$Arguments) {
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $Exe; $info.UseShellExecute = $false; $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true; $info.RedirectStandardError = $true
    foreach ($a in $Arguments) { $info.ArgumentList.Add($a) }
    $p = [Diagnostics.Process]::Start($info)
    $err = $p.StandardError.ReadToEndAsync(); $null = $p.StandardOutput.ReadToEndAsync()
    if (-not $p.WaitForExit(300000)) { $p.Kill($true); throw "timeout: $($Arguments -join ' ')" }
    if ($p.ExitCode -ne 0) { throw "op failed ($($p.ExitCode)): $($Arguments -join ' '): $($err.GetAwaiter().GetResult())" }
}

# Open tube along +Y (glTF) from 0 to 1 m, radius $Radius, 21 rings, 12 segments, outward winding, TEXCOORD_0.
function Write-Tube([string]$Path, [string]$NodeName, [double]$Radius) {
    $rings = 21; $segments = 12
    $memory = [IO.MemoryStream]::new(); $writer = [IO.BinaryWriter]::new($memory)
    for ($r = 0; $r -lt $rings; $r++) { for ($s = 0; $s -lt $segments; $s++) {
        $angle = 2.0 * [Math]::PI * $s / $segments
        $writer.Write([single]($Radius * [Math]::Cos($angle))); $writer.Write([single]($r * 0.05)); $writer.Write([single]($Radius * [Math]::Sin($angle))) } }
    $count = $rings * $segments; $positions = 12 * $count
    for ($r = 0; $r -lt $rings; $r++) { for ($s = 0; $s -lt $segments; $s++) {
        $writer.Write([single]($s / $segments)); $writer.Write([single](1.0 - $r / ($rings - 1))) } }
    $uvBytes = 8 * $count
    $indexCount = 0
    for ($r = 0; $r -lt $rings - 1; $r++) { for ($s = 0; $s -lt $segments; $s++) {
        $a = [uint32]($r * $segments + $s); $b = [uint32]($r * $segments + ($s + 1) % $segments)
        $c = [uint32]($b + $segments); $d = [uint32]($a + $segments)
        foreach ($i in @($a, $c, $b, $a, $d, $c)) { $writer.Write([uint32]$i) }
        $indexCount += 6 } }
    $bytes = $memory.ToArray(); $writer.Dispose(); $memory.Dispose()
    $doc = @{
        asset = @{ version = '2.0' }; scene = 0; scenes = @(@{ nodes = @(0) }); nodes = @(@{ mesh = 0; name = $NodeName })
        meshes = @(@{ primitives = @(@{ attributes = @{ POSITION = 0; TEXCOORD_0 = 1 }; indices = 2; mode = 4 }) })
        buffers = @(@{ byteLength = $bytes.Length })
        bufferViews = @(@{ buffer = 0; byteOffset = 0; byteLength = $positions }, @{ buffer = 0; byteOffset = $positions; byteLength = $uvBytes },
                        @{ buffer = 0; byteOffset = $positions + $uvBytes; byteLength = 4 * $indexCount })
        accessors = @(@{ bufferView = 0; componentType = 5126; count = $count; type = 'VEC3'; min = @(-$Radius, 0, -$Radius); max = @($Radius, 1, $Radius) },
                      @{ bufferView = 1; componentType = 5126; count = $count; type = 'VEC2' },
                      @{ bufferView = 2; componentType = 5125; count = $indexCount; type = 'SCALAR' })
    }
    $json = [Text.Encoding]::UTF8.GetBytes(($doc | ConvertTo-Json -Depth 20 -Compress))
    $jsonSize = [int]([Math]::Ceiling($json.Length / 4.0) * 4); $binSize = [int]([Math]::Ceiling($bytes.Length / 4.0) * 4)
    $file = [IO.File]::Create($Path); $w = [IO.BinaryWriter]::new($file)
    try {
        foreach ($v in [uint32[]]@(0x46546C67, 2, (28 + $jsonSize + $binSize), $jsonSize, 0x4E4F534A)) { $w.Write($v) }
        $w.Write([byte[]]$json); for ($i = $json.Length; $i -lt $jsonSize; $i++) { $w.Write([byte]32) }
        $w.Write([uint32]$binSize); $w.Write([uint32]0x004E4942); $w.Write([byte[]]$bytes); for ($i = $bytes.Length; $i -lt $binSize; $i++) { $w.Write([byte]0) }
    } finally { $w.Dispose(); $file.Dispose() }
}

function Crc32([byte[]]$Bytes) {
    [int64]$crc = 4294967295
    foreach ($b in $Bytes) { $crc = $crc -bxor $b; for ($k = 0; $k -lt 8; $k++) { if ($crc -band 1) { $crc = ($crc -shr 1) -bxor 3988292384 } else { $crc = $crc -shr 1 } } }
    return [uint32]($crc -bxor 4294967295)
}
function Be32([Collections.Generic.List[byte]]$List, [uint32]$Value) { foreach ($shift in 24, 16, 8, 0) { $List.Add([byte](($Value -shr $shift) -band 0xFF)) } }
function Add-Chunk([Collections.Generic.List[byte]]$Png, [string]$Type, [byte[]]$Data) {
    Be32 $Png ([uint32]$Data.Length); $body = [Collections.Generic.List[byte]]::new()
    $body.AddRange([Text.Encoding]::ASCII.GetBytes($Type)); $body.AddRange($Data); $Png.AddRange($body); Be32 $Png (Crc32 $body.ToArray())
}
# An 8-bit PNG (stored deflate) of $Width x $Height with a two-tone vertical split: $Left for u < 0.5, $Right otherwise
# (one byte per channel; 3 channels RGB or 4 RGBA by the pixel arrays' length).
function Write-Png([string]$Path, [int]$Width, [int]$Height, [int[]]$Left, [int[]]$Right) {
    $channels = $Left.Count; $colorType = @{ 3 = 2; 4 = 6 }[$channels]
    $raw = [Collections.Generic.List[byte]]::new()
    for ($y = 0; $y -lt $Height; $y++) { $raw.Add(0); for ($x = 0; $x -lt $Width; $x++) { $px = if ($x -lt $Width / 2) { $Left } else { $Right }; foreach ($c in $px) { $raw.Add([byte]$c) } } }
    $z = [Collections.Generic.List[byte]]::new(); $z.AddRange([byte[]](0x78, 0x01))
    $offset = 0
    while ($offset -lt $raw.Count) {
        $n = [Math]::Min(65535, $raw.Count - $offset); $final = if ($offset + $n -ge $raw.Count) { 1 } else { 0 }
        $z.Add([byte]$final); $z.AddRange([byte[]](($n -band 0xFF), ($n -shr 8), ((-bnot $n) -band 0xFF), (((-bnot $n) -shr 8) -band 0xFF)))
        $z.AddRange($raw.GetRange($offset, $n)); $offset += $n
    }
    [uint32]$a = 1; [uint32]$b = 0; foreach ($c in $raw) { $a = ($a + $c) % 65521; $b = ($b + $a) % 65521 }; Be32 $z ([uint32](($b -shl 16) -bor $a))
    $png = [Collections.Generic.List[byte]]::new(); $png.AddRange([byte[]](0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A))
    $ihdr = [Collections.Generic.List[byte]]::new(); Be32 $ihdr ([uint32]$Width); Be32 $ihdr ([uint32]$Height); $ihdr.AddRange([byte[]](8, $colorType, 0, 0, 0))
    Add-Chunk $png 'IHDR' $ihdr.ToArray(); Add-Chunk $png 'IDAT' $z.ToArray(); Add-Chunk $png 'IEND' ([byte[]]@())
    [IO.File]::WriteAllBytes($Path, $png.ToArray())
}

# 1. Sources: two tubes, the skeleton (Blender Z-up; root unweighted at the origin), weights, maps (64 px).
Write-Tube (Join-Path $src 'body.glb') 'Body' 0.1
Write-Tube (Join-Path $src 'hair.glb') 'Hair' 0.06
$bones = @(
    [ordered]@{ name = 'root'; parent = -1; head = @(0, 0, 0); tail = @(0, 0.1, 0); bind = @(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1); deform = $false },
    [ordered]@{ name = 'lower'; parent = 0; head = @(0, 0, 0); tail = @(0, 0, 0.5); bind = @(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1); deform = $true },
    [ordered]@{ name = 'upper'; parent = 1; head = @(0, 0, 0.5); tail = @(0, 0, 1.0); bind = @(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0.5, 0, 0, 0, 1); deform = $true })
$null = Write-Json (Join-Path $src 'skeleton.json') ([ordered]@{ schema = 'uzasset.skeleton/1'; units = 'm'; bones = $bones })
foreach ($piece in 'body', 'hair') {
    $dir = Join-Path $Out "weights-$piece"
    Run-Op @('op', 'rig.weights', '--source', "mesh=$(Join-Path $src "$piece.glb")", '--source', "skeleton=$(Join-Path $src 'skeleton.json')",
             '--output-dir', $dir, '--seed-radius', '0.15', '--blend-width', '0.1', '--z-up')
    Copy-Item -LiteralPath (Join-Path $dir 'weights.json') -Destination (Join-Path $src "w-$piece.json")
}
Write-Png (Join-Path $maps 'Body_BaseColor.png') 64 64 @(222, 160, 110) @(180, 120, 80)
Write-Png (Join-Path $maps 'Body_Normal.png') 64 64 @(128, 128, 255) @(128, 128, 255)
Write-Png (Join-Path $maps 'Body_ORM.png') 64 64 @(255, 160, 0) @(255, 200, 0)
Write-Png (Join-Path $maps 'Hair_BaseColor.png') 64 64 @(60, 40, 25, 255) @(60, 40, 25, 255)
Write-Png (Join-Path $maps 'Hair_Normal.png') 64 64 @(128, 128, 255) @(128, 128, 255)
Write-Png (Join-Path $maps 'Hair_ORM.png') 64 64 @(255, 210, 0) @(255, 210, 0)
Write-Png (Join-Path $maps 'Hair_Opacity.png') 64 64 @(255, 255, 255) @(0, 0, 0)
# The delivery GLB embeds the hair card's RGBA base colour with the same alpha as Hair_Opacity's red channel.
Write-Png (Join-Path $src 'Hair_BaseColorAlpha.png') 64 64 @(60, 40, 25, 255) @(60, 40, 25, 0)

# 2. The delivery: one combined skinned mesh with sections Body (opaque) and Hair (MASK, two-sided).
$rel = 'maps'
$manifest = [ordered]@{ schema = 'uzasset.delivery-manifest/1'; name = $Name; z_up = $true; skeleton = 'skeleton.json'
    pieces = @(
        [ordered]@{ name = 'body'; mesh = 'body.glb'; weights = 'w-body.json'
            materials = @([ordered]@{ domain = 0; name = 'Body'; base_color = "$rel/Body_BaseColor.png"; normal = "$rel/Body_Normal.png"; orm = "$rel/Body_ORM.png"
                metallic_factor = 1; roughness_factor = 1; alpha_mode = 'OPAQUE'; double_sided = $false }) },
        [ordered]@{ name = 'hair'; mesh = 'hair.glb'; weights = 'w-hair.json'; placement = @(1, 0, 0, 0.25, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1)
            materials = @([ordered]@{ domain = 0; name = 'Hair'; base_color = 'Hair_BaseColorAlpha.png'; normal = "$rel/Hair_Normal.png"; orm = "$rel/Hair_ORM.png"
                metallic_factor = 1; roughness_factor = 1; alpha_mode = 'MASK'; alpha_cutoff = 0.333; double_sided = $true }) })
    lod_ratios = @(1.0); textures = [ordered]@{ max_side = 2048; normal_bit_depth = 8; orm_bit_depth = 8 } }
$null = Write-Json (Join-Path $src 'delivery.json') $manifest
$deliver = Join-Path $Out 'deliver'
Run-Op @('op', 'delivery.consolidate', '--source', "manifest=$(Join-Path $src 'delivery.json')", '--output-dir', $deliver)
$glb = Join-Path $deliver "SKM_$Name.glb"

# 3. The FBX through the panel-chosen Blender bridge, in the engine-check layout (Armature object, rest file).
$export = Join-Path $Out 'export'
$info = [Diagnostics.ProcessStartInfo]::new()
$info.FileName = $Blender; $info.UseShellExecute = $false; $info.CreateNoWindow = $true
$info.RedirectStandardOutput = $true; $info.RedirectStandardError = $true
foreach ($a in @('-b', '--factory-startup', '--python-exit-code', '2', '--python', (Join-Path $PSScriptRoot 'fbx_bridge_check_blender.py'), '--',
                 '--glb', $glb, '--out', $export, '--engine-layout', '--name', $Name)) { $info.ArgumentList.Add($a) }
$p = [Diagnostics.Process]::Start($info)
$stdout = $p.StandardOutput.ReadToEndAsync(); $stderr = $p.StandardError.ReadToEndAsync()
if (-not $p.WaitForExit(300000)) { $p.Kill($true); throw 'Blender bridge timeout' }
[IO.File]::WriteAllText((Join-Path $Out 'blender-bridge.log'), $stdout.GetAwaiter().GetResult() + "`n--- stderr`n" + $stderr.GetAwaiter().GetResult())
$bridge = Get-Content -LiteralPath (Join-Path $export 'fbx-bridge-report.json') -Raw | ConvertFrom-Json
if ($p.ExitCode -ne 0 -or $bridge.status -ne 'pass') { throw "FBX bridge failed: $(@($bridge.failures) -join '; ')" }

$files = [ordered]@{}
foreach ($f in Get-ChildItem -LiteralPath $Out -Recurse -File) { $files[[IO.Path]::GetRelativePath($Out, $f.FullName).Replace('\', '/')] = Hash $f.FullName }
$null = Write-Json (Join-Path $Out 'fixture.json') ([ordered]@{ schema = 'uzasset.engine-gate-fixture/1'; name = $Name; exe = $Exe; exe_sha256 = (Hash $Exe)
    blender = $bridge.blender; sets = @('Body', 'Hair'); masked_sets = @('Hair'); maps = 'src/maps'; fbx = "export/SKM_$Name.fbx"; rest = 'export/skm_rest.json'
    glb = "deliver/SKM_$Name.glb"; bridge_measures = $bridge.measures; files = $files })
Write-Output "engine gate fixture: $Out (bridge $($bridge.status), $($bridge.measures.vertices) vertices)"
