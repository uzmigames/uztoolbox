param([string]$Exe, [switch]$FixtureOnly, [string]$WorkRoot = '', [string]$FixtureDirectory = '')
# -WorkRoot: folder for this run's scratch (default Toolbox/out/test-work); -FixtureDirectory: where -FixtureOnly
# writes the shared tetrahedron fixture (default Toolbox/out/cook-fixture).

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$ctx = @{ Count = 0 }
$outRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out'))
$workRoot = if ($WorkRoot) { [IO.Path]::GetFullPath($WorkRoot) } else { Join-Path $outRoot 'test-work' }
$work = Join-Path $workRoot ('cook-' + [Guid]::NewGuid().ToString('N'))

function Check([bool]$Condition, [string]$Message) {
    if (-not $Condition) { throw "Assertion failed: $Message" }
    $ctx.Count++
}

function Near([double]$Actual, [double]$Expected) { return [Math]::Abs($Actual - $Expected) -lt 1e-5 }

function Write-Tetra([string]$Path, [switch]$Degenerate, [switch]$FloatCollapse, [switch]$Mirrored) {
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    $positions = [single[]]@(0,0,0, 2,0,0, 0,3,0, 0.25,0.5,4)
    if ($Degenerate) { $positions = [single[]]@(0,0,0, 0,0,0, 0,0,0, 0,0,0) }
    foreach ($value in $positions) { $writer.Write($value) }
    foreach ($value in [single[]]@(0.1,0.2, 0.8,0.2, 0.1,0.9, 0.65,0.75)) { $writer.Write($value) }
    foreach ($value in [uint16[]]@(0,2,1, 0,1,3, 0,3,2, 1,2,3)) { $writer.Write($value) }
    $bin = $memory.ToArray(); $writer.Dispose(); $memory.Dispose()
    $doc = @{
        asset = @{ version = '2.0' }; scene = 0; scenes = @(@{ nodes = @(0) })
        nodes = @(@{ mesh = 0; translation = @(0.75,1.25,-2.5); scale = @(1.5,2,0.5) })
        materials = @(@{ name = 'first-material' }, @{ name = 'second-material' })
        meshes = @(@{ primitives = @(
            @{ attributes = @{ POSITION = 0; TEXCOORD_0 = 1 }; indices = 2; material = 0; mode = 4 },
            @{ attributes = @{ POSITION = 0; TEXCOORD_0 = 1 }; indices = 3; material = 1; mode = 4 }) })
        buffers = @(@{ byteLength = $bin.Length })
        bufferViews = @(@{ buffer = 0; byteOffset = 0; byteLength = 48 },
            @{ buffer = 0; byteOffset = 48; byteLength = 32 },
            @{ buffer = 0; byteOffset = 80; byteLength = 12 },
            @{ buffer = 0; byteOffset = 92; byteLength = 12 })
        accessors = @(@{ bufferView = 0; componentType = 5126; count = 4; type = 'VEC3' },
            @{ bufferView = 1; componentType = 5126; count = 4; type = 'VEC2' },
            @{ bufferView = 2; componentType = 5123; count = 6; type = 'SCALAR' },
            @{ bufferView = 3; componentType = 5123; count = 6; type = 'SCALAR' })
    }
    if ($FloatCollapse) { $doc.nodes[0].translation = @(1e10,1e10,1e10) }
    if ($Mirrored) { $doc.nodes[0].scale = @(-1.5,2,0.5) }
    $json = [Text.Encoding]::UTF8.GetBytes(($doc | ConvertTo-Json -Depth 20 -Compress))
    $padded = [int]([Math]::Ceiling($json.Length / 4.0) * 4)
    $file = [IO.File]::Open($Path, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write)
    $writer = [IO.BinaryWriter]::new($file)
    try {
        foreach ($v in [uint32[]]@(0x46546C67, 2, (28 + $padded + $bin.Length), $padded, 0x4E4F534A)) { $writer.Write($v) }
        $writer.Write([byte[]]$json)
        for ($i = $json.Length; $i -lt $padded; $i++) { $writer.Write([byte]32) }
        $writer.Write([uint32]$bin.Length); $writer.Write([uint32]0x004E4942); $writer.Write([byte[]]$bin)
    } finally { $writer.Dispose(); $file.Dispose() }
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

if ($FixtureOnly) {
    $fixtureDir = if ($FixtureDirectory) { [IO.Path]::GetFullPath($FixtureDirectory) } else { Join-Path $outRoot 'cook-fixture' }
    [IO.Directory]::CreateDirectory($fixtureDir) | Out-Null
    $fixture = Join-Path $fixtureDir 'asymmetric-tetrahedron.glb'
    if (-not (Test-Path -LiteralPath $fixture)) { $null = Write-Tetra $fixture }
    Write-Output $fixture
    exit 0
}
if (-not $Exe) { throw '-Exe is required unless -FixtureOnly is selected' }
$Exe = (Resolve-Path -LiteralPath $Exe).Path

function Run-Exe([string[]]$Arguments) {
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $Exe; $info.UseShellExecute = $false; $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true; $info.RedirectStandardError = $true
    foreach ($arg in $Arguments) { $info.ArgumentList.Add($arg) }
    $process = [Diagnostics.Process]::Start($info)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync(); $stderr = $process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit(10000)) { throw 'UzAsset3D exceeded the 10-second fixture deadline' }
        return @{ Code = $process.ExitCode; Out = $stdout.GetAwaiter().GetResult(); Err = $stderr.GetAwaiter().GetResult() }
    } finally {
        if (-not $process.HasExited) { $process.Kill($true); $null = $process.WaitForExit(5000) }
        $process.Dispose()
    }
}

function Cook([string]$InputPath, [string]$OutputPath, [string[]]$Extra = @()) {
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $Exe; $info.UseShellExecute = $false; $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true; $info.RedirectStandardError = $true
    foreach ($arg in @('cook-preview', $InputPath, '--output', $OutputPath) + $Extra) { $info.ArgumentList.Add($arg) }
    $process = [Diagnostics.Process]::Start($info)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync(); $stderr = $process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit(10000)) { throw 'cook-preview exceeded 10-second fixture deadline' }
        return @{ Code = $process.ExitCode; Out = $stdout.GetAwaiter().GetResult(); Err = $stderr.GetAwaiter().GetResult() }
    } finally {
        if (-not $process.HasExited) { $process.Kill($true); $null = $process.WaitForExit(5000) }
        $process.Dispose()
    }
}

function Read-Mesh([string]$Path) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    Check ($bytes.Length -ge 96) 'mesh contains header, LOD and submesh records'
    $header = @(for ($i = 0; $i -lt 16; $i++) { [BitConverter]::ToUInt32($bytes, $i * 4) })
    Check ($header[0] -eq 0x534D5A55 -and $header[1] -eq 2 -and $header[2] -eq 0) 'UZMS version2 static flags'
    Check ($header[3] -eq 1 -and $header[4] -eq 1) 'one LOD and submesh per material mesh'
    Check ($header[5] -eq $header[6] -and $header[5] % 3 -eq 0 -and $header[5] -ge 3) 'triangle-soup vertex and index counts agree'
    Check ($header[7] -eq 48 -and $header[8] -eq 4) 'runtime-compatible48-byte vertices and32-bit indices'
    Check ($header[9] -ge 96 -and $header[9] % 64 -eq 0 -and $header[10] % 64 -eq 0) 'vertex/index regions64-byte aligned'
    Check ($header[9] + $header[5] * 48 -le $header[10] -and
        $header[10] + $header[6] * 4 -le $bytes.Length) 'binary ranges fit file without overlap'
    foreach ($reserved in $header[11..15]) { Check ($reserved -eq 0) 'reserved header field zero' }
    Check ([BitConverter]::ToUInt32($bytes, 64) -eq 0 -and [BitConverter]::ToUInt32($bytes, 68) -eq 0 -and
        [BitConverter]::ToUInt32($bytes, 72) -eq 1) 'LOD0 references single submesh'
    Check (Near ([BitConverter]::ToSingle($bytes, 76)) 0) 'LOD0 threshold zero'
    Check ([BitConverter]::ToUInt32($bytes, 80) -eq 0 -and [BitConverter]::ToUInt32($bytes, 84) -eq 0 -and
        [BitConverter]::ToUInt32($bytes, 88) -eq $header[6]) 'submesh covers entire index range'
    for ($i = 96; $i -lt $header[9]; $i++) { Check ($bytes[$i] -eq 0) 'metadata padding zero' }
    for ($i = $header[9] + $header[5] * 48; $i -lt $header[10]; $i++) { Check ($bytes[$i] -eq 0) 'vertex padding zero' }
    $vertices = [Collections.Generic.List[object]]::new()
    for ($i = 0; $i -lt $header[5]; $i++) {
        $values = @(for ($j = 0; $j -lt 12; $j++) { [BitConverter]::ToSingle($bytes, [int]($header[9] + 48 * $i + 4 * $j)) })
        foreach ($v in $values) { Check ([double]::IsFinite($v)) 'vertex attribute finite' }
        Check (Near ([Math]::Sqrt($values[3]*$values[3] + $values[4]*$values[4] + $values[5]*$values[5])) 1) 'generated normal unit length'
        Check (Near ([Math]::Sqrt($values[8]*$values[8] + $values[9]*$values[9] + $values[10]*$values[10])) 1) 'neutral tangent unit length'
        Check (Near ($values[3]*$values[8] + $values[4]*$values[9] + $values[5]*$values[10]) 0) 'neutral tangent orthogonal to normal'
        Check ((Near $values[11] 1) -or (Near $values[11] -1)) 'tangent handedness is +1 or -1'
        $vertices.Add($values)
        Check ([BitConverter]::ToUInt32($bytes, [int]($header[10] + 4 * $i)) -eq $i) 'triangle soup indices keep the source corner order (det -1 mapping)'
    }
    return @{ Vertices = $vertices; Material = [BitConverter]::ToUInt32($bytes, 92) }
}

function Check-Geometry($Mesh, [int[]]$SourceIndices) {
    # Analytic evaluated metre coordinates after node scale/translation and the det -1 basis mapping
    # engine(x, y, z) = gltf(z, -x, y).
    $positions = @(@(-2.5,-0.75,1.25), @(-2.5,-3.75,1.25), @(-2.5,-0.75,7.25), @(-0.5,-1.125,2.25))
    $uv = @(@(0.1,0.2), @(0.8,0.2), @(0.1,0.9), @(0.65,0.75))
    for ($i = 0; $i -lt $SourceIndices.Count; $i++) {
        $sourceIndex = $SourceIndices[$i]
        $vertex = $Mesh.Vertices[$i]
        for ($axis = 0; $axis -lt 3; $axis++) {
            Check (Near $vertex[$axis] $positions[$sourceIndex][$axis]) 'scene transform, metre scale and basis match analytic vertex'
        }
        Check ((Near $vertex[6] $uv[$sourceIndex][0]) -and (Near $vertex[7] $uv[$sourceIndex][1])) 'per-corner UV preserved'
    }
    for ($i = 0; $i -lt $SourceIndices.Count; $i += 3) {
        $a = $Mesh.Vertices[$i]; $b = $Mesh.Vertices[$i+1]; $c = $Mesh.Vertices[$i+2]
        $u = @(($b[0]-$a[0]), ($b[1]-$a[1]), ($b[2]-$a[2]))
        $v = @(($c[0]-$a[0]), ($c[1]-$a[1]), ($c[2]-$a[2]))
        $cross = @(($u[1]*$v[2]-$u[2]*$v[1]), ($u[2]*$v[0]-$u[0]*$v[2]), ($u[0]*$v[1]-$u[1]*$v[0]))
        $length = [Math]::Sqrt($cross[0]*$cross[0]+$cross[1]*$cross[1]+$cross[2]*$cross[2])
        foreach ($vertex in @($a,$b,$c)) {
            for ($axis = 0; $axis -lt 3; $axis++) {
                # The reflection turns the glTF counter-clockwise front normal into minus the edge cross product.
                Check (Near $vertex[3+$axis] (-$cross[$axis]/$length)) 'outward flat normal is the negated edge cross product'
            }
        }
    }
}

try {
    [IO.Directory]::CreateDirectory($work) | Out-Null
    $source = Join-Path $work 'asymmetric tetrahedron.glb'
    $sourceHash = Write-Tetra $source
    $output = Join-Path $work 'cooked preview'
    $result = Cook $source $output
    Check ($result.Code -eq 0) "valid cook succeeds: $($result.Err)"
    Check (Test-Path -LiteralPath (Join-Path $output 'scene.uzscene')) 'saved scene emitted'
    Check (Test-Path -LiteralPath (Join-Path $output 'manifest.json')) 'saved manifest emitted'
    $files = @(Get-ChildItem -LiteralPath $output -Filter '*.uzmesh')
    Check ($files.Count -eq 2) 'material domains separated into two meshes'
    $meshes = @($files | Sort-Object Name | ForEach-Object { Read-Mesh $_.FullName })
    Check ($meshes[0].Vertices.Count -eq 6 -and $meshes[1].Vertices.Count -eq 6) 'two triangle-soup faces per material'
    Check-Geometry $meshes[0] @(0,2,1,0,1,3)
    Check-Geometry $meshes[1] @(0,3,2,1,2,3)
    $manifest = Get-Content -LiteralPath (Join-Path $output 'manifest.json') -Raw | ConvertFrom-Json -AsHashtable
    Check ($manifest.schema -eq 'uzasset.preview-cook-manifest@1' -and
        $manifest.operation -eq 'preview.cook@1') 'manifest identifies preview.cook version1'
    Check ($manifest.source.files.Count -eq 1 -and $manifest.source.files[0].sha256 -eq $sourceHash) 'manifest hashes exact source'
    Check ($manifest.source.triangle_count -eq 4 -and $manifest.source.material_domain_count -eq 2) 'manifest records source face/material counts'
    Check ($manifest.meshes.Count -eq 2 -and $manifest.meshes[0].material_domain -eq 0 -and
        $manifest.meshes[1].material_domain -eq 1) 'manifest preserves separate source material domains'
    Check ($manifest.coordinate_basis.determinant -eq -1 -and $manifest.coordinate_basis.scale -eq 1 -and $manifest.coordinate_basis.position_mapping -eq 'engine(x, y, z) = gltf(z, -x, y)') 'det -1 basis mapping at metre scale recorded'
    Check ($manifest.coordinate_basis.winding -match 'source corner order') 'manifest records that the corner order is kept'
    Check ($manifest.uzmesh.vertex_stride -eq 48 -and $manifest.uzmesh.index_stride -eq 4) 'manifest layout agrees with runtime binary'
    Check ($manifest.limitations.Count -gt 0 -and $manifest.capability -eq 'diagnostic_geometry_preview') 'diagnostic limitations explicit'
    $minimum = @(-2.5,-3.75,1.25); $maximum = @(-0.5,-0.75,7.25)
    for ($axis = 0; $axis -lt 3; $axis++) {
        Check (Near $manifest.geometry.bounds_min[$axis] $minimum[$axis]) 'manifest minimum bounds match evaluated vertices'
        Check (Near $manifest.geometry.bounds_max[$axis] $maximum[$axis]) 'manifest maximum bounds match evaluated vertices'
    }
    Check ($manifest.outputs.Count -eq 3) 'manifest inventories meshes and scene'
    foreach ($artifact in $manifest.outputs) {
        $artifactPath = Join-Path $output $artifact.file
        Check ((Get-FileHash -LiteralPath $artifactPath -Algorithm SHA256).Hash.ToLowerInvariant() -eq $artifact.sha256) 'output hash matches saved artifact'
        Check ((Get-Item -LiteralPath $artifactPath).Length -eq $artifact.bytes) 'output byte length matches manifest'
    }
    $scene = Get-Content -LiteralPath (Join-Path $output 'scene.uzscene') -Raw | ConvertFrom-Json -AsHashtable
    $meshEntities = @($scene.entities | Where-Object { $_.components.ContainsKey('mesh') })
    Check ($meshEntities.Count -eq 2) 'scene references both material-domain meshes'
    foreach ($entity in $meshEntities) {
        Check (Test-Path -LiteralPath (Join-Path $output $entity.components.mesh.asset)) 'scene mesh reference resolves in cook output'
    }
    Check ($manifest.scene.camera.near -gt 0 -and $manifest.scene.camera.far -gt $manifest.scene.camera.near) 'scene camera clip planes valid'
    # Default camera: three-quarter preset (glTF (3, 2, 3) = engine (3, -3, 2) direction) at 1.2 x the sphere-fitting
    # distance, 50 degrees.
    $centre = @(-1.5, -2.25, 4.25); $radius = 3.5
    $fit = $radius / [Math]::Sin(25.0 * [Math]::PI / 180.0)
    $tq = @(3, -3, 2) | ForEach-Object { $_ / [Math]::Sqrt(22.0) }
    Check ($manifest.scene.camera.preset -eq 'three-quarter' -and $manifest.scene.camera.fov -eq 50 -and $manifest.scene.camera.distance_factor -eq 1.2) 'default camera is the three-quarter preset'
    Check ([Math]::Abs($manifest.scene.camera.distance_m - 1.2 * $fit) -lt 1e-6) 'default camera distance fits the bounding sphere times 1.2'
    for ($axis = 0; $axis -lt 3; $axis++) {
        Check ([Math]::Abs($manifest.scene.camera.direction_engine[$axis] - $tq[$axis]) -lt 1e-9) 'default camera direction is engine (3, -3, 2) normalised'
        Check ([Math]::Abs($manifest.scene.camera.position[$axis] - ($centre[$axis] + $tq[$axis] * 1.2 * $fit)) -lt 1e-4) 'default camera position = centre + direction x distance'
        Check ([Math]::Abs($manifest.scene.camera.look_at[$axis] - $centre[$axis]) -lt 1e-5) 'default camera looks at the bounds centre'
    }
    Check ($null -eq $manifest.selection) 'no selection entity without --select-face'
    Check (@($scene.entities | Where-Object { $_.name -eq 'PreviewSelection' }).Count -eq 0) 'scene has no selection entity by default'
    Check ((Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash.ToLowerInvariant() -eq $sourceHash) 'cook preserves source bytes'
    $before = @{}
    foreach ($file in Get-ChildItem -LiteralPath $output -File) { $before[$file.Name] = (Get-FileHash -LiteralPath $file.FullName).Hash }
    Check ((Cook $source $output).Code -ne 0) 'existing output directory rejected'
    Check (@(Get-ChildItem -LiteralPath $output -File).Count -eq $before.Count) 'existing output file inventory preserved'
    foreach ($file in Get-ChildItem -LiteralPath $output -File) {
        Check ($before.ContainsKey($file.Name) -and $before[$file.Name] -eq (Get-FileHash -LiteralPath $file.FullName).Hash) 'existing output bytes preserved'
    }
    $glbBytes = [IO.File]::ReadAllBytes($source)
    $jsonLength = [BitConverter]::ToUInt32($glbBytes, 12)
    $externalDoc = [Text.Encoding]::UTF8.GetString($glbBytes, 20, $jsonLength) | ConvertFrom-Json -AsHashtable
    $externalDoc.buffers[0].uri = 'tetra.bin'
    $binOffset = 28 + $jsonLength
    $binBytes = [byte[]]::new($glbBytes.Length - $binOffset)
    [Array]::Copy($glbBytes, $binOffset, $binBytes, 0, $binBytes.Length)
    [IO.File]::WriteAllBytes((Join-Path $work 'tetra.bin'), $binBytes)
    $gltf = Join-Path $work 'external.gltf'
    [IO.File]::WriteAllText($gltf, ($externalDoc | ConvertTo-Json -Depth 20 -Compress), [Text.UTF8Encoding]::new($false))
    $gltfOutput = Join-Path $work 'gltf-output'
    Check ((Cook $gltf $gltfOutput).Code -eq 0) 'static glTF with external buffer cooks'
    foreach ($mesh in $files) {
        Check ((Get-FileHash -LiteralPath $mesh.FullName).Hash -eq
            (Get-FileHash -LiteralPath (Join-Path $gltfOutput $mesh.Name)).Hash) 'glTF and GLB cook identical mesh bytes'
    }
    $invalid = Join-Path $work 'invalid.glb'
    [IO.File]::WriteAllText($invalid, 'not a GLB')
    $invalidOutput = Join-Path $work 'invalid-output'
    Check ((Cook $invalid $invalidOutput).Code -ne 0 -and -not (Test-Path -LiteralPath $invalidOutput)) 'invalid source leaves no final directory'
    $degenerate = Join-Path $work 'degenerate.glb'
    $null = Write-Tetra $degenerate -Degenerate
    $degenerateOutput = Join-Path $work 'degenerate-output'
    Check ((Cook $degenerate $degenerateOutput).Code -ne 0 -and -not (Test-Path -LiteralPath $degenerateOutput)) 'degenerate geometry leaves no final directory'
    foreach ($kind in @('float-collapse', 'mirrored')) {
        $badSource = Join-Path $work "$kind.glb"
        if ($kind -eq 'float-collapse') { $null = Write-Tetra $badSource -FloatCollapse }
        else { $null = Write-Tetra $badSource -Mirrored }
        $badOutput = Join-Path $work "$kind-output"
        Check ((Cook $badSource $badOutput).Code -ne 0 -and -not (Test-Path -LiteralPath $badOutput)) "$kind input rejected without final directory"
    }

    # ---- Camera presets (phase18 1.3): named by the camera's side of the model in glTF axes ----
    $presets = @{ front = @(1, 0, 0); back = @(-1, 0, 0); right = @(0, -1, 0); left = @(0, 1, 0)
        top = @([Math]::Sin(3 * [Math]::PI / 180), 0, [Math]::Cos(3 * [Math]::PI / 180))
        bottom = @([Math]::Sin(3 * [Math]::PI / 180), 0, -[Math]::Cos(3 * [Math]::PI / 180)) }
    foreach ($preset in $presets.Keys) {
        $presetOutput = Join-Path $work "camera-$preset"
        $run = Cook $source $presetOutput @('--camera', $preset, '--distance-factor', '2', '--fov', '40')
        Check ($run.Code -eq 0) "camera preset $preset cooks: $($run.Err)"
        $m = Get-Content -LiteralPath (Join-Path $presetOutput 'manifest.json') -Raw | ConvertFrom-Json -AsHashtable
        $expectedFit = 2 * $radius / [Math]::Sin(20.0 * [Math]::PI / 180.0)
        Check ($m.scene.camera.preset -eq $preset -and $m.scene.camera.fov -eq 40 -and $m.scene.camera.distance_factor -eq 2) "preset $preset recorded with its fov and factor"
        Check ([Math]::Abs($m.scene.camera.distance_m - $expectedFit) -lt 1e-6) "preset $preset distance = factor x sphere fit at 40 degrees"
        for ($axis = 0; $axis -lt 3; $axis++) {
            Check ([Math]::Abs($m.scene.camera.direction_engine[$axis] - $presets[$preset][$axis]) -lt 1e-9) "preset $preset direction"
            Check ([Math]::Abs($m.scene.camera.position[$axis] - ($centre[$axis] + $presets[$preset][$axis] * $expectedFit)) -lt 1e-4) "preset $preset position"
        }
        $sceneCamera = @((Get-Content -LiteralPath (Join-Path $presetOutput 'scene.uzscene') -Raw | ConvertFrom-Json -AsHashtable).entities | Where-Object { $_.components.ContainsKey('camera') })[0]
        Check ($sceneCamera.components.camera.fov -eq 40 -and $sceneCamera.components.camera.look_at.Count -eq 3) "preset $preset scene camera carries the fov and look-at"
    }
    # Custom camera: glTF-basis eye/look-at remapped with engine(x, y, z) = gltf(z, x, y) and reported back in glTF.
    $customOutput = Join-Path $work 'camera-custom'
    $run = Cook $source $customOutput @('--camera', 'custom', '--camera-eye', '1,2,3', '--camera-look-at', '0.5,-1,0')
    Check ($run.Code -eq 0) "custom camera cooks: $($run.Err)"
    $m = Get-Content -LiteralPath (Join-Path $customOutput 'manifest.json') -Raw | ConvertFrom-Json -AsHashtable
    Check ((Near $m.scene.camera.position[0] 3) -and (Near $m.scene.camera.position[1] -1) -and (Near $m.scene.camera.position[2] 2)) 'custom eye remapped to the engine basis'
    Check ((Near $m.scene.camera.look_at[0] 0) -and (Near $m.scene.camera.look_at[1] -0.5) -and (Near $m.scene.camera.look_at[2] -1)) 'custom look-at remapped to the engine basis'
    Check ((Near $m.scene.camera.eye_gltf[0] 1) -and (Near $m.scene.camera.eye_gltf[1] 2) -and (Near $m.scene.camera.eye_gltf[2] 3)) 'custom eye reported back in glTF axes'
    Check ($m.scene.camera.preset -eq 'custom' -and $null -eq $m.scene.camera.distance_factor) 'custom camera has no distance factor'
    Check ([Math]::Abs($m.scene.camera.distance_m - [Math]::Sqrt(0.25 + 9 + 9)) -lt 1e-6) 'custom camera distance is the eye to look-at distance'
    Check ($m.scene.camera.near -gt 0 -and $m.scene.camera.far -gt $m.scene.camera.near) 'custom camera clip planes valid'
    foreach ($bad in @(@('--camera', 'sideways'), @('--camera-eye', '1,2,3'), @('--camera', 'custom', '--camera-eye', '1,2,3'),
            @('--camera', 'custom', '--camera-eye', '1,2,3', '--camera-look-at', '1,2,3'), @('--fov', '200'), @('--distance-factor', '0.01'),
            @('--camera-eye', 'a,b,c', '--camera', 'custom', '--camera-look-at', '0,0,0'), @('--camera', 'front', '--camera', 'back'))) {
        $badOutput = Join-Path $work ('bad-camera-' + [Guid]::NewGuid().ToString('N'))
        $run = Cook $source $badOutput $bad
        Check ($run.Code -eq 1 -and -not (Test-Path -LiteralPath $badOutput)) "invalid camera options refused without output: $($bad -join ' ')"
    }

    # ---- Linked selection (phase18 1.3): the selected source faces as an emissive PreviewSelection entity ----
    $selectionOutput = Join-Path $work 'selection'
    $run = Cook $source $selectionOutput @('--select-face', '3', '--select-face', '1', '--select-face', '3', '--highlight-intensity', '2')
    Check ($run.Code -eq 0) "selection cooks: $($run.Err)"
    $m = Get-Content -LiteralPath (Join-Path $selectionOutput 'manifest.json') -Raw | ConvertFrom-Json -AsHashtable
    Check (-not (Compare-Object @(1, 3) @($m.selection.source_faces))) 'selection faces are sorted and unique in the manifest'
    Check ($m.selection.entity -eq 'PreviewSelection' -and $m.selection.file -eq 'selection.uzmesh' -and $m.selection.triangle_count -eq 2) 'selection entity and file recorded'
    Check ($m.selection.emissive_intensity -eq 2 -and $m.selection.emissive_color.Count -eq 3) 'selection highlight material recorded'
    Check ([Math]::Abs($m.selection.offset_m - [Math]::Max(0.002 * $radius, 0.0005)) -lt 1e-9) 'selection offset is 0.2 % of the bounds radius'
    $selectionFile = Join-Path $selectionOutput 'selection.uzmesh'
    Check ((Get-FileHash -LiteralPath $selectionFile -Algorithm SHA256).Hash.ToLowerInvariant() -eq $m.selection.sha256) 'selection file hash recorded'
    Check (@($m.outputs | Where-Object { $_.role -eq 'selection' -and $_.file -eq 'selection.uzmesh' }).Count -eq 1 -and $m.outputs.Count -eq 4) 'selection listed in the outputs'
    $selectionMesh = Read-Mesh $selectionFile
    Check ($selectionMesh.Vertices.Count -eq 6) 'selection mesh holds the two selected faces'
    # Faces 1 (source 0,1,3; material 0) and 3 (source 1,2,3; material 1), each corner offset along the outward face
    # normal (the negated cross product of the mapped edges under the det -1 mapping).
    $positions = @(@(-2.5,-0.75,1.25), @(-2.5,-3.75,1.25), @(-2.5,-0.75,7.25), @(-0.5,-1.125,2.25))
    $faceSources = @(@(0,1,3), @(1,2,3))
    for ($f = 0; $f -lt 2; $f++) {
        $corners = $faceSources[$f]
        $a = $positions[$corners[0]]; $b = $positions[$corners[1]]; $c = $positions[$corners[2]]
        $u = @(($b[0]-$a[0]), ($b[1]-$a[1]), ($b[2]-$a[2])); $v = @(($c[0]-$a[0]), ($c[1]-$a[1]), ($c[2]-$a[2]))
        $n = @(-($u[1]*$v[2]-$u[2]*$v[1]), -($u[2]*$v[0]-$u[0]*$v[2]), -($u[0]*$v[1]-$u[1]*$v[0]))
        $len = [Math]::Sqrt($n[0]*$n[0]+$n[1]*$n[1]+$n[2]*$n[2])
        for ($k = 0; $k -lt 3; $k++) {
            $vertex = $selectionMesh.Vertices[$f * 3 + $k]
            for ($axis = 0; $axis -lt 3; $axis++) {
                Check ([Math]::Abs($vertex[$axis] - ($positions[$corners[$k]][$axis] + $m.selection.offset_m * $n[$axis] / $len)) -lt 1e-4) 'selection corner = source corner + offset x flat normal'
            }
        }
    }
    $selectionScene = Get-Content -LiteralPath (Join-Path $selectionOutput 'scene.uzscene') -Raw | ConvertFrom-Json -AsHashtable
    $selectionEntity = @($selectionScene.entities | Where-Object { $_.name -eq 'PreviewSelection' })
    Check ($selectionEntity.Count -eq 1 -and $selectionEntity[0].components.mesh.asset -eq 'selection.uzmesh') 'scene carries one PreviewSelection entity'
    $material = $selectionEntity[0].components.material
    Check ($material.emissiveIntensity -eq 2 -and (Near $material.emissiveColorR 0.23) -and (Near $material.emissiveColorG 0.86) -and (Near $material.emissiveColorB 0.79)) 'selection material is the UV view highlight colour (scene_loader material component keys)'
    Check ($material.blendMode -eq 'Translucent' -and (Near $material.baseColorR 0.23) -and (Near $material.baseColorG 0.86) -and (Near $material.baseColorB 0.79)) 'selection material is translucent (forward pass emission) and tinted'
    Check ($m.selection.blend_mode -eq 'Translucent' -and $m.selection.base_color.Count -eq 3) 'manifest records the selection blend mode and tint'
    Check (@($selectionScene.entities | Where-Object { $_.components.ContainsKey('mesh') }).Count -eq 3) 'selection adds one mesh entity to the two material meshes'
    $badSelection = Join-Path $work 'selection-out-of-range'
    $run = Cook $source $badSelection @('--select-face', '4')
    Check ($run.Code -eq 1 -and -not (Test-Path -LiteralPath $badSelection) -and $run.Err.Contains('outside')) 'a selected face beyond the triangle count is refused'
    $badSelection = Join-Path $work 'selection-negative'
    Check ((Cook $source $badSelection @('--select-face', '-1')).Code -eq 1 -and -not (Test-Path -LiteralPath $badSelection)) 'a negative face index is refused'

    # ---- compare-captures (phase18 1.4): CPU comparison of two PNGs, no renderer ----
    Add-Type -AssemblyName System.Drawing
    function Write-Png([string]$Path, [int]$W, [int]$H, [scriptblock]$Pixel) {
        $bitmap = [Drawing.Bitmap]::new($W, $H, [Drawing.Imaging.PixelFormat]::Format24bppRgb)
        try {
            for ($y = 0; $y -lt $H; $y++) { for ($x = 0; $x -lt $W; $x++) { $bitmap.SetPixel($x, $y, (& $Pixel $x $y)) } }
            $bitmap.Save($Path, [Drawing.Imaging.ImageFormat]::Png)
        } finally { $bitmap.Dispose() }
    }
    $pngA = Join-Path $work 'compare-a.png'; $pngB = Join-Path $work 'compare-b.png'; $pngSmall = Join-Path $work 'compare-small.png'
    Write-Png $pngA 16 8 { param($x, $y) [Drawing.Color]::FromArgb(10 * $x, 20 * $y, 100) }
    # B differs from A in a 3 x 2 block at (4..6, 2..3) by +40 red and nowhere else.
    Write-Png $pngB 16 8 { param($x, $y) if ($x -ge 4 -and $x -le 6 -and $y -ge 2 -and $y -le 3) { [Drawing.Color]::FromArgb(10 * $x + 40, 20 * $y, 100) } else { [Drawing.Color]::FromArgb(10 * $x, 20 * $y, 100) } }
    Write-Png $pngSmall 8 8 { param($x, $y) [Drawing.Color]::FromArgb(0, 0, 0) }
    $same = Run-Exe @('compare-captures', $pngA, $pngA)
    $sameJson = $same.Out | ConvertFrom-Json
    Check ($same.Code -eq 0 -and $sameJson.mismatching_pixels -eq 0 -and $sameJson.compared_pixels -eq 128 -and $sameJson.max_abs_difference -eq 0 -and $null -eq $sameJson.mismatch_box) 'identical images compare equal (exit 0)'
    Check ($sameJson.first_sha256 -eq (Get-FileHash -LiteralPath $pngA -Algorithm SHA256).Hash.ToLowerInvariant() -and $sameJson.first_sha256 -eq $sameJson.second_sha256) 'comparison records both input hashes'
    $diffPng = Join-Path $work 'compare-diff.png'
    $different = Run-Exe @('compare-captures', $pngA, $pngB, '--difference', $diffPng)
    $diffJson = $different.Out | ConvertFrom-Json
    Check ($different.Code -eq 2 -and $diffJson.mismatching_pixels -eq 6 -and $diffJson.max_abs_difference -eq 40) 'the 6 changed pixels are counted with their maximum difference (exit 2)'
    Check ([Math]::Abs($diffJson.mismatch_fraction - 6.0 / 128.0) -lt 1e-12 -and [Math]::Abs($diffJson.mean_abs_difference - (6.0 * 40.0) / (3.0 * 128.0)) -lt 1e-9) 'mismatch fraction and mean difference computed over every pixel and channel'
    Check ($diffJson.mismatch_box.left -eq 4 -and $diffJson.mismatch_box.top -eq 2 -and $diffJson.mismatch_box.right -eq 6 -and $diffJson.mismatch_box.bottom -eq 3) 'mismatch box bounds the changed block'
    Check ((Test-Path -LiteralPath $diffPng) -and (Get-FileHash -LiteralPath $diffPng -Algorithm SHA256).Hash.ToLowerInvariant() -eq $diffJson.difference_sha256) 'difference image published and hashed'
    $diffBitmap = [Drawing.Bitmap]::new($diffPng)
    try {
        Check ($diffBitmap.Width -eq 16 -and $diffBitmap.Height -eq 8) 'difference image has the compared size'
        Check ($diffBitmap.GetPixel(5, 2).R -eq 40 -and $diffBitmap.GetPixel(0, 0).R -eq 0 -and $diffBitmap.GetPixel(7, 2).R -eq 0) 'difference image holds the per-pixel maximum RGB difference'
    } finally { $diffBitmap.Dispose() }
    $tolerant = Run-Exe @('compare-captures', $pngA, $pngB, '--tolerance', '40')
    Check ($tolerant.Code -eq 0 -and ($tolerant.Out | ConvertFrom-Json).mismatching_pixels -eq 0) 'a tolerance of 40 absorbs the 40-level difference'
    $diffHash = (Get-FileHash -LiteralPath $diffPng -Algorithm SHA256).Hash
    Check ((Run-Exe @('compare-captures', $pngA, $pngB, '--difference', $diffPng)).Code -eq 1 -and (Get-FileHash -LiteralPath $diffPng -Algorithm SHA256).Hash -eq $diffHash) 'an existing difference path is never overwritten'
    Check ((Run-Exe @('compare-captures', $pngA, $pngSmall)).Code -eq 1) 'images of different sizes are refused'
    Check ((Run-Exe @('compare-captures', $pngA, $source)).Code -eq 1) 'a non-PNG input is refused'
    Check ((Run-Exe @('compare-captures', $pngA, $pngB, '--tolerance', '256')).Code -eq 1) 'a tolerance above 255 is refused'

    # ---- Camera orbit (phase18 1.3): yaw turns front toward right, pitch raises; custom takes no orbit ----
    $orbitOutput = Join-Path $work 'orbit-yaw'
    Check ((Cook $source $orbitOutput @('--camera', 'front', '--yaw', '90')).Code -eq 0) 'front + yaw 90 cooks'
    $m = Get-Content -LiteralPath (Join-Path $orbitOutput 'manifest.json') -Raw | ConvertFrom-Json -AsHashtable
    for ($axis = 0; $axis -lt 3; $axis++) { Check ([Math]::Abs($m.scene.camera.direction_engine[$axis] - $presets['right'][$axis]) -lt 1e-9) 'front + yaw 90 equals the right preset' }
    Check ($m.scene.camera.yaw_deg -eq 90 -and $m.scene.camera.pitch_deg -eq 0) 'orbit angles recorded'
    $orbitOutput = Join-Path $work 'orbit-pitch'
    Check ((Cook $source $orbitOutput @('--camera', 'front', '--pitch', '-30')).Code -eq 0) 'front + pitch -30 cooks'
    $m = Get-Content -LiteralPath (Join-Path $orbitOutput 'manifest.json') -Raw | ConvertFrom-Json -AsHashtable
    $expected = @([Math]::Cos(-30 * [Math]::PI / 180), 0, [Math]::Sin(-30 * [Math]::PI / 180))
    for ($axis = 0; $axis -lt 3; $axis++) { Check ([Math]::Abs($m.scene.camera.direction_engine[$axis] - $expected[$axis]) -lt 1e-9) 'pitch -30 lowers the front camera' }
    $orbitOutput = Join-Path $work 'orbit-clamp'
    Check ((Cook $source $orbitOutput @('--camera', 'top', '--pitch', '20')).Code -eq 0) 'top + pitch 20 cooks (clamped)'
    $m = Get-Content -LiteralPath (Join-Path $orbitOutput 'manifest.json') -Raw | ConvertFrom-Json -AsHashtable
    Check ([Math]::Abs($m.scene.camera.direction_engine[2] - [Math]::Sin(89 * [Math]::PI / 180)) -lt 1e-9) 'elevation clamped to 89 degrees'
    foreach ($bad in @(@('--yaw', '400'), @('--pitch', '-181'), @('--yaw', 'x'), @('--camera', 'custom', '--camera-eye', '1,2,3', '--camera-look-at', '0,0,0', '--yaw', '10'))) {
        $badOutput = Join-Path $work ('bad-orbit-' + [Guid]::NewGuid().ToString('N'))
        Check ((Cook $source $badOutput $bad).Code -eq 1 -and -not (Test-Path -LiteralPath $badOutput)) "invalid orbit refused: $($bad -join ' ')"
    }

    # ---- Material views (phase18 1.4): the source GLB material carried into the scene ----
    function To-Engine($v) { return @($v[2], -$v[0], $v[1]) }   # the cook's det -1 position/direction mapping
    function New-PngBytes([int]$W, [int]$H, [scriptblock]$Pixel, [string]$Format = 'Png') {
        $bitmap = [Drawing.Bitmap]::new($W, $H, [Drawing.Imaging.PixelFormat]::Format24bppRgb)
        try {
            for ($y = 0; $y -lt $H; $y++) { for ($x = 0; $x -lt $W; $x++) { $bitmap.SetPixel($x, $y, (& $Pixel $x $y)) } }
            $stream = [IO.MemoryStream]::new(); $bitmap.Save($stream, [Drawing.Imaging.ImageFormat]::$Format); return ,$stream.ToArray()
        } finally { $bitmap.Dispose() }
    }
    # -TexturesJson replaces the generated textures array, -ExtraJson adds top-level members (samplers,
    # extensionsUsed), -VertexColors adds a COLOR_0 attribute.
    function Write-MaterialQuad([string]$Path, [byte[][]]$Images, [string[]]$Mimes, [string]$MaterialJson, [double[]]$Normal = $null,
                                [string]$TexturesJson = '', [string]$ExtraJson = '', [switch]$VertexColors) {
        $geo = [IO.MemoryStream]::new(); $w = [IO.BinaryWriter]::new($geo)
        foreach ($v in [single[]]@(-0.5,-0.5,0, 0.5,-0.5,0, 0.5,0.5,0, -0.5,0.5,0)) { $w.Write($v) }
        foreach ($v in [single[]]@(0,1, 1,1, 1,0, 0,0)) { $w.Write($v) }
        if ($Normal) { for ($k = 0; $k -lt 4; $k++) { foreach ($c in $Normal) { $w.Write([single]$c) } } }
        foreach ($i in [uint16[]]@(0,1,2, 0,2,3)) { $w.Write($i) }
        if ($VertexColors) { for ($k = 0; $k -lt 4; $k++) { foreach ($c in [single[]]@(1, 0.5, 0.25, 1)) { $w.Write($c) } } }
        $geoBytes = $geo.ToArray(); $w.Dispose(); $geo.Dispose()
        $views = [Collections.Generic.List[string]]::new()
        $views.Add('{"buffer":0,"byteOffset":0,"byteLength":48}'); $views.Add('{"buffer":0,"byteOffset":48,"byteLength":32}')
        $attributes = '"POSITION":0,"TEXCOORD_0":1'; $accessors = [Collections.Generic.List[string]]::new()
        $accessors.Add('{"bufferView":0,"componentType":5126,"count":4,"type":"VEC3","min":[-0.5,-0.5,0],"max":[0.5,0.5,0]}')
        $accessors.Add('{"bufferView":1,"componentType":5126,"count":4,"type":"VEC2"}')
        $offset = 80
        if ($Normal) { $views.Add('{"buffer":0,"byteOffset":80,"byteLength":48}'); $accessors.Add('{"bufferView":2,"componentType":5126,"count":4,"type":"VEC3"}'); $attributes += ',"NORMAL":2'; $offset = 128 }
        $views.Add('{"buffer":0,"byteOffset":' + $offset + ',"byteLength":12}'); $accessors.Add('{"bufferView":' + ($views.Count - 1) + ',"componentType":5123,"count":6,"type":"SCALAR"}')
        $indexAccessor = $accessors.Count - 1
        if ($VertexColors) {
            $views.Add('{"buffer":0,"byteOffset":' + ($offset + 12) + ',"byteLength":64}'); $accessors.Add('{"bufferView":' + ($views.Count - 1) + ',"componentType":5126,"count":4,"type":"VEC4"}')
            $attributes += ',"COLOR_0":' + ($accessors.Count - 1)
        }
        $bin = [Collections.Generic.List[byte]]::new(); $bin.AddRange($geoBytes)
        $imageJson = @(); $textureJson = @()
        for ($k = 0; $k -lt $Images.Count; $k++) {
            while ($bin.Count % 4) { $bin.Add(0) }
            $views.Add('{"buffer":0,"byteOffset":' + $bin.Count + ',"byteLength":' + $Images[$k].Length + '}')
            $imageJson += '{"bufferView":' + ($views.Count - 1) + ',"mimeType":"' + $Mimes[$k] + '"}'; $textureJson += '{"source":' + $k + '}'
            $bin.AddRange($Images[$k])
        }
        while ($bin.Count % 4) { $bin.Add(0) }
        $texturesText = if ($TexturesJson) { $TexturesJson } else { $textureJson -join ',' }
        $json = '{"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],"meshes":[{"primitives":[{"attributes":{' + $attributes + '},"indices":' + $indexAccessor + ',"material":0,"mode":4}]}],"materials":[' + $MaterialJson + '],"textures":[' + $texturesText + '],"images":[' + ($imageJson -join ',') + '],"buffers":[{"byteLength":' + $bin.Count + '}],"bufferViews":[' + ($views -join ',') + '],"accessors":[' + ($accessors -join ',') + ']' + $(if ($ExtraJson) { ',' + $ExtraJson } else { '' }) + '}'
        $jsonBytes = [Text.Encoding]::UTF8.GetBytes($json.PadRight([int]([Math]::Ceiling($json.Length / 4.0) * 4)))
        $file = [IO.File]::Open($Path, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write); $writer = [IO.BinaryWriter]::new($file)
        try {
            foreach ($v in [uint32[]]@(0x46546C67, 2, (28 + $jsonBytes.Length + $bin.Count), $jsonBytes.Length, 0x4E4F534A)) { $writer.Write($v) }
            $writer.Write($jsonBytes); $writer.Write([uint32]$bin.Count); $writer.Write([uint32]0x004E4942); $writer.Write($bin.ToArray())
        } finally { $writer.Dispose(); $file.Dispose() }
    }
    function Read-Png([string]$Path) {
        $bitmap = [Drawing.Bitmap]::new($Path)
        try { $pixels = @{}; for ($y = 0; $y -lt $bitmap.Height; $y++) { for ($x = 0; $x -lt $bitmap.Width; $x++) { $pixels["$x,$y"] = $bitmap.GetPixel($x, $y) } }; return @{ W = $bitmap.Width; H = $bitmap.Height; P = $pixels } } finally { $bitmap.Dispose() }
    }
    # Base colour 4x4 quadrants, metallic-roughness 2x2 (G and B vary), occlusion 4x4 (R varies), normal 2x2 tilted +u.
    $baseBytes = New-PngBytes 4 4 { param($x, $y) if ($y -lt 2) { if ($x -lt 2) { [Drawing.Color]::FromArgb(255,0,0) } else { [Drawing.Color]::FromArgb(0,255,0) } } else { if ($x -lt 2) { [Drawing.Color]::FromArgb(0,0,255) } else { [Drawing.Color]::FromArgb(255,255,255) } } }
    $mrBytes = New-PngBytes 2 2 { param($x, $y) [Drawing.Color]::FromArgb(7, 100 + 50 * $x, 200 - 60 * $y) }
    $occBytes = New-PngBytes 4 4 { param($x, $y) [Drawing.Color]::FromArgb(40 * $x + 10 * $y, 0, 0) }
    $normalBytes = New-PngBytes 2 2 { param($x, $y) [Drawing.Color]::FromArgb(218,128,218) }
    $materialJson = '{"name":"textured","pbrMetallicRoughness":{"baseColorTexture":{"index":0},"metallicRoughnessTexture":{"index":1},"baseColorFactor":[1,0.5,0.25,1],"metallicFactor":0.5,"roughnessFactor":0.8},"occlusionTexture":{"index":2,"strength":0.6},"normalTexture":{"index":3,"scale":0.75},"emissiveFactor":[0.5,0.25,0]}'
    $textured = Join-Path $work 'textured quad.glb'
    Write-MaterialQuad $textured @($baseBytes, $mrBytes, $occBytes, $normalBytes) @('image/png','image/png','image/png','image/png') $materialJson
    $texturedHash = (Get-FileHash -LiteralPath $textured -Algorithm SHA256).Hash.ToLowerInvariant()
    $materialOutput = Join-Path $work 'material view'
    $run = Cook $textured $materialOutput @('--channel', 'material', '--camera', 'front')
    Check ($run.Code -eq 0) "material view cooks: $($run.Err)"
    $m = Get-Content -LiteralPath (Join-Path $materialOutput 'manifest.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 64
    $sceneM = Get-Content -LiteralPath (Join-Path $materialOutput 'scene.uzscene') -Raw | ConvertFrom-Json -AsHashtable -Depth 64
    $component = @($sceneM.entities | Where-Object { $_.name -eq 'PreviewMesh_0000' })[0].components.material
    Check ($m.capability -eq 'material_preview' -and $m.material_view.channel -eq 'material' -and $m.material_view.materials.Count -eq 1) 'material view recorded in the manifest'
    Check ($component.albedo -eq 'image-0000.png' -and $component.normal -eq 'image-0003-normal.png' -and $component.orm -eq 'material-0000-orm.png' -and $component.emissive -eq 'white.png') 'material component carries albedo, normal, ORM and emissive paths'
    Check ((Near $component.baseColorR 1) -and (Near $component.baseColorG 0.5) -and (Near $component.baseColorB 0.25) -and (Near $component.roughnessMultiplier 0.8) -and (Near $component.metallicMultiplier 0.5)) 'base colour factor and metallic/roughness factors carried'
    Check ((Near $component.normalIntensity 0.75) -and (Near $component.aoIntensity 0.6) -and (Near $component.emissiveColorR 0.5) -and (Near $component.emissiveColorG 0.25) -and (Near $component.emissiveColorB 0) -and (Near $component.emissiveIntensity 1)) 'normal scale, occlusion strength and emissive factor carried'
    $baseFile = Join-Path $materialOutput 'image-0000.png'
    Check ([Convert]::ToBase64String([IO.File]::ReadAllBytes($baseFile)) -eq [Convert]::ToBase64String($baseBytes)) 'base colour image written with its embedded bytes'
    foreach ($texture in @('image-0000.png', 'image-0003-normal.png', 'material-0000-orm.png', 'white.png')) {
        $entry = @($m.outputs | Where-Object { $_.file -eq $texture -and $_.role -eq 'texture' })
        Check ($entry.Count -eq 1 -and $entry[0].sha256 -eq (Get-FileHash -LiteralPath (Join-Path $materialOutput $texture) -Algorithm SHA256).Hash.ToLowerInvariant()) "texture output listed with its hash: $texture"
    }
    $orm = Read-Png (Join-Path $materialOutput 'material-0000-orm.png')
    Check ($orm.W -eq 2 -and $orm.H -eq 2) 'ORM takes the metallic-roughness size'
    for ($y = 0; $y -lt 2; $y++) { for ($x = 0; $x -lt 2; $x++) {
        $p = $orm.P["$x,$y"]
        $occR = 40 * (2 * $x) + 10 * (2 * $y)   # nearest occlusion texel (2x, 2y) of the 4x4 map
        Check ($p.R -eq $occR) "ORM R is the occlusion texel ($x,$y)"
        Check ($p.G -eq [int][Math]::Floor((100 + 50 * $x) * 0.8 + 0.5)) "ORM G is roughness times its factor ($x,$y)"
        Check ($p.B -eq [int][Math]::Floor((200 - 60 * $y) * 0.5 + 0.5)) "ORM B is metallic times its factor ($x,$y)"
    } }
    $white = Read-Png (Join-Path $materialOutput 'white.png')
    Check ($white.W -eq 4 -and $white.P['0,0'].R -eq 255 -and $white.P['3,3'].B -eq 255) 'white emissive texture generated for the factor-only emission'
    $record = $m.material_view.materials[0]
    Check ($record.normal_map -eq $true -and $record.name -eq 'textured' -and $record.mesh -eq 'mesh-0000.uzmesh') 'material record names the mesh and the normal map'
    Check ($m.material_view.tangents -match 'UV gradients' -and $m.geometry.normals -match 'flat face normals' -and $m.material_view.uv_tangent_fallbacks -eq 0) 'quad without NORMAL: flat normals, tangents from the UV gradients'
    $quadMesh = Read-Mesh (Join-Path $materialOutput 'mesh-0000.uzmesh')
    $tangent = To-Engine @(1, 0, 0); $normal = To-Engine @(0, 0, 1); $bitangent = To-Engine @(0, 1, 0)   # image up = glTF +Y here
    $crossNT = @(($normal[1]*$tangent[2]-$normal[2]*$tangent[1]), ($normal[2]*$tangent[0]-$normal[0]*$tangent[2]), ($normal[0]*$tangent[1]-$normal[1]*$tangent[0]))
    $expectedW = if (($crossNT[0]*$bitangent[0] + $crossNT[1]*$bitangent[1] + $crossNT[2]*$bitangent[2]) -lt 0) { -1 } else { 1 }
    Check ($expectedW -eq -1) 'under the det -1 mapping cross(N, T) points away from image up, so w must be -1'
    foreach ($vertex in $quadMesh.Vertices) {
        for ($axis = 0; $axis -lt 3; $axis++) {
            Check (Near $vertex[8 + $axis] $tangent[$axis]) 'UV tangent is the engine image of glTF +X (increasing u)'
            Check (Near $vertex[3 + $axis] $normal[$axis]) 'flat normal is the engine image of glTF +Z'
        }
        Check (Near $vertex[11] $expectedW) 'tangent handedness: cross(N, T) * w points toward image up (increasing 1 - v)'
    }
    # Single channels: the channel as the albedo of a rough dielectric.
    $channelChecks = @{ roughness = @{ C = 1; F = 0.8 }; metallic = @{ C = 2; F = 0.5 } }
    foreach ($channel in $channelChecks.Keys) {
        $out = Join-Path $work "channel-$channel"
        Check ((Cook $textured $out @('--channel', $channel)).Code -eq 0) "channel $channel cooks"
        $c = @((Get-Content -LiteralPath (Join-Path $out 'scene.uzscene') -Raw | ConvertFrom-Json -AsHashtable -Depth 64).entities | Where-Object { $_.name -eq 'PreviewMesh_0000' })[0].components.material
        Check ($c.albedo -eq "material-0000-$channel.png" -and (Near $c.metallicMultiplier 0) -and (Near $c.roughnessMultiplier 1) -and -not $c.ContainsKey('normal') -and -not $c.ContainsKey('orm')) "channel $channel is the albedo of a rough dielectric"
        $grey = Read-Png (Join-Path $out "material-0000-$channel.png")
        for ($y = 0; $y -lt 2; $y++) { for ($x = 0; $x -lt 2; $x++) {
            $texel = if ($channelChecks[$channel].C -eq 1) { 100 + 50 * $x } else { 200 - 60 * $y }
            $value = [int][Math]::Floor($texel * $channelChecks[$channel].F + 0.5)
            Check ($grey.P["$x,$y"].R -eq $value -and $grey.P["$x,$y"].G -eq $value) "channel $channel texel ($x,$y) is the source channel times its factor"
        } }
    }
    $out = Join-Path $work 'channel-occlusion'
    Check ((Cook $textured $out @('--channel', 'occlusion')).Code -eq 0) 'channel occlusion cooks'
    $grey = Read-Png (Join-Path $out 'material-0000-occlusion.png')
    Check ($grey.W -eq 4 -and $grey.P['3,1'].R -eq 130) 'occlusion channel is the occlusion R channel (factor 1)'
    $out = Join-Path $work 'channel-base'
    Check ((Cook $textured $out @('--channel', 'base_color')).Code -eq 0) 'channel base_color cooks'
    $c = @((Get-Content -LiteralPath (Join-Path $out 'scene.uzscene') -Raw | ConvertFrom-Json -AsHashtable -Depth 64).entities | Where-Object { $_.name -eq 'PreviewMesh_0000' })[0].components.material
    Check ($c.albedo -eq 'image-0000.png' -and (Near $c.baseColorG 0.5)) 'base_color channel shows the texture with its factor'
    $out = Join-Path $work 'channel-emissive'
    Check ((Cook $textured $out @('--channel', 'emissive')).Code -eq 0) 'channel emissive cooks'
    $c = @((Get-Content -LiteralPath (Join-Path $out 'scene.uzscene') -Raw | ConvertFrom-Json -AsHashtable -Depth 64).entities | Where-Object { $_.name -eq 'PreviewMesh_0000' })[0].components.material
    Check ($c.albedo -eq 'white.png' -and (Near $c.baseColorR 0.5) -and (Near $c.baseColorG 0.25)) 'emissive channel without a texture shows the factor'
    $out = Join-Path $work 'channel-normal'
    Check ((Cook $textured $out @('--channel', 'normal')).Code -eq 0) 'channel normal cooks'
    $c = @((Get-Content -LiteralPath (Join-Path $out 'scene.uzscene') -Raw | ConvertFrom-Json -AsHashtable -Depth 64).entities | Where-Object { $_.name -eq 'PreviewMesh_0000' })[0].components.material
    Check ($c.albedo -eq 'image-0003-normal.png' -and -not $c.ContainsKey('normal')) 'normal channel shows the normal map as the albedo'
    # The untextured tetrahedron: each domain gets its material's glTF defaults; no texture files.
    $out = Join-Path $work 'material-untextured'
    Check ((Cook $source $out @('--channel', 'material')).Code -eq 0) 'material view of an untextured source cooks'
    $m = Get-Content -LiteralPath (Join-Path $out 'manifest.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 64
    Check ($m.material_view.materials.Count -eq 2 -and @($m.outputs | Where-Object { $_.role -eq 'texture' }).Count -eq 0) 'untextured source: two materials, no texture files'
    $c = $m.material_view.materials[0].component
    Check ((Near $c.metallicMultiplier 1) -and (Near $c.roughnessMultiplier 1) -and (Near $c.baseColorR 1) -and -not $c.ContainsKey('albedo')) 'materials without pbrMetallicRoughness use the glTF defaults, no albedo path'
    Check ($m.geometry.normals -match 'no usable NORMAL') 'a source without NORMAL keeps flat normals and says why'
    # A source NORMAL is carried per corner instead of the flat normal.
    $tilted = @([Math]::Sin(30 * [Math]::PI / 180), 0, [Math]::Cos(30 * [Math]::PI / 180))
    $withNormals = Join-Path $work 'quad with normals.glb'
    Write-MaterialQuad $withNormals @(,$baseBytes) @('image/png') '{"pbrMetallicRoughness":{"baseColorTexture":{"index":0},"metallicFactor":0}}' $tilted
    $out = Join-Path $work 'material-normals'
    Check ((Cook $withNormals $out @('--channel', 'material')).Code -eq 0) 'material view with source normals cooks'
    $m = Get-Content -LiteralPath (Join-Path $out 'manifest.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 64
    Check ($m.geometry.normals -match 'source NORMAL') 'manifest says the source NORMAL is used'
    $expectedNormal = To-Engine $tilted
    foreach ($vertex in (Read-Mesh (Join-Path $out 'mesh-0000.uzmesh')).Vertices) {
        for ($axis = 0; $axis -lt 3; $axis++) { Check ([Math]::Abs($vertex[3 + $axis] - $expectedNormal[$axis]) -lt 1e-5) 'source normal (engine basis) written per corner' }
    }
    # A JPEG metallic-roughness texture cannot be decoded for the ORM: factors still apply, the reason is recorded.
    $jpegMr = New-PngBytes 2 2 { param($x, $y) [Drawing.Color]::FromArgb(0, 128, 128) } 'Jpeg'
    $jpegSource = Join-Path $work 'jpeg mr.glb'
    Write-MaterialQuad $jpegSource @($baseBytes, $jpegMr) @('image/png', 'image/jpeg') '{"pbrMetallicRoughness":{"baseColorTexture":{"index":0},"metallicRoughnessTexture":{"index":1},"metallicFactor":0.25,"roughnessFactor":0.5}}'
    $out = Join-Path $work 'material-jpeg'
    Check ((Cook $jpegSource $out @('--channel', 'material')).Code -eq 0) 'material view with a JPEG metallic-roughness texture cooks'
    $m = Get-Content -LiteralPath (Join-Path $out 'manifest.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 64
    $c = $m.material_view.materials[0].component
    Check (-not $c.ContainsKey('orm') -and (Near $c.metallicMultiplier 0.25) -and (Near $c.roughnessMultiplier 0.5) -and (@($m.material_view.materials[0].notes) -join ' ') -match 'JPEG') 'JPEG metallic-roughness: no ORM, factors applied, reason recorded'
    # Per-artifact notices: every source material feature a material view does not render is listed, with where it
    # is; a source using none of them gets none, and every material view states its rendering assumptions.
    $plain = Get-Content -LiteralPath (Join-Path $materialOutput 'manifest.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 64
    Check (@($plain.material_view.notices).Count -eq 0 -and $plain.material_view.notices_omitted -eq 0) 'a source without unrendered features gets no notices'
    foreach ($key in @('colour_spaces', 'channel_views', 'sampling', 'faces', 'alpha', 'uv', 'lighting', 'output')) {
        Check ($plain.material_view.rendering_assumptions[$key] -is [string] -and $plain.material_view.rendering_assumptions[$key].Length -gt 20) "material view states its rendering assumption: $key"
    }
    Check ($plain.material_view.rendering_assumptions.colour_spaces -match 'sRGB' -and $plain.material_view.rendering_assumptions.sampling -match 'anisotropic' -and $plain.material_view.rendering_assumptions.faces -match 'back-face') 'assumptions name the sRGB slots, the sampler and the culling'
    Check ((@($plain.limitations) -join ' ') -match 'material_view\.notices') 'limitations point to the notices'
    $noticeSource = Join-Path $work 'notices quad.glb'
    $noticeMaterials = '{"name":"cutout","alphaMode":"MASK","alphaCutoff":0.25,"doubleSided":true,"pbrMetallicRoughness":{"baseColorTexture":{"index":0,"extensions":{"KHR_texture_transform":{"scale":[2,2]}}},"metallicRoughnessTexture":{"index":1,"texCoord":1}},"extensions":{"KHR_materials_emissive_strength":{"emissiveStrength":4}}},{"name":"glass","alphaMode":"BLEND"}'
    Write-MaterialQuad $noticeSource @($baseBytes, $mrBytes) @('image/png', 'image/png') $noticeMaterials -TexturesJson '{"source":0,"sampler":0},{"source":1,"sampler":1}' `
        -ExtraJson '"samplers":[{"magFilter":9728,"wrapS":33071},{"magFilter":9729,"minFilter":9987,"wrapS":10497,"wrapT":10497}],"extensionsUsed":["KHR_texture_transform","KHR_materials_emissive_strength","KHR_lights_punctual"]' -VertexColors
    $out = Join-Path $work 'material-notices'
    $run = Cook $noticeSource $out @('--channel', 'material')
    Check ($run.Code -eq 0) "material view of the notices source cooks: $($run.Err)"
    $m = Get-Content -LiteralPath (Join-Path $out 'manifest.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 64
    $notices = @($m.material_view.notices)
    $expected = @(
        @{ K = 'alpha_mode'; M = 0; A = "material 0 'cutout'"; D = 'alphaMode MASK \(alphaCutoff 0\.25\) is not rendered' },
        @{ K = 'double_sided'; M = 0; A = "material 0 'cutout'"; D = 'doubleSided is not rendered' },
        @{ K = 'material_extension'; M = 0; A = "material 0 'cutout'"; D = '^KHR_materials_emissive_strength is not rendered' },
        @{ K = 'texture_transform'; M = 0; A = "material 0 'cutout' baseColorTexture \(texture 0, sampler 0\)"; D = 'KHR_texture_transform .* not applied' },
        @{ K = 'sampler'; M = 0; A = "material 0 'cutout' baseColorTexture \(texture 0, sampler 0\)"; D = '^magFilter NEAREST, wrapS CLAMP_TO_EDGE not applied' },
        @{ K = 'uv_set'; M = 0; A = "material 0 'cutout' metallicRoughnessTexture \(texture 1, sampler 1\)"; D = '^texCoord 1 is not carried' },
        @{ K = 'alpha_mode'; M = 1; A = "material 1 'glass'"; D = 'alphaMode BLEND is not rendered' },
        @{ K = 'vertex_color'; M = 0; A = 'mesh 0 primitive 0 \(material 0\)'; D = '^COLOR_0 vertex colours are not applied' },
        @{ K = 'extension'; M = $null; A = 'asset extensionsUsed'; D = '^KHR_lights_punctual is used by the asset' })
    Check ($notices.Count -eq $expected.Count -and $m.material_view.notices_omitted -eq 0) "notices source: $($expected.Count) notices (got $($notices.Count))"
    for ($i = 0; $i -lt [Math]::Min($notices.Count, $expected.Count); $i++) {
        $n = $notices[$i]; $e = $expected[$i]
        Check ($n.kind -eq $e.K -and $n.material -eq $e.M -and $n.artifact -match ('^' + $e.A + '$') -and $n.detail -match $e.D) "notice $i is $($e.K) on $($e.A) ($($n.kind) / $($n.artifact) / $($n.detail))"
    }
    Check (-not (@($notices | Where-Object { $_.artifact -match 'sampler 1' -and $_.kind -eq 'sampler' }).Count)) 'a sampler matching the runtime (LINEAR, LINEAR_MIPMAP_LINEAR, REPEAT) gets no notice'
    $out = Join-Path $work 'diagnostic-notices'
    Check ((Cook $noticeSource $out @()).Code -eq 0) 'the default diagnostic view of the notices source cooks'
    $m = Get-Content -LiteralPath (Join-Path $out 'manifest.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 64
    Check ($null -eq $m.material_view -and $m.capability -eq 'diagnostic_geometry_preview') 'the diagnostic view carries no material view, so it claims no material parity'
    $out = Join-Path $work 'channel-bogus'
    Check ((Cook $textured $out @('--channel', 'bogus')).Code -eq 1 -and -not (Test-Path -LiteralPath $out)) 'an unknown channel is refused'
    Check ((Get-FileHash -LiteralPath $textured -Algorithm SHA256).Hash.ToLowerInvariant() -eq $texturedHash) 'material cooks leave the source unchanged'
    Write-Output "cook_preview_tests: $($ctx.Count) assertions passed"
} finally {
    $resolved = [IO.Path]::GetFullPath($work)
    if (-not $resolved.StartsWith($workRoot.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'Refusing cleanup outside owned test-work directory'
    }
    if (Test-Path -LiteralPath $resolved) { Remove-Item -LiteralPath $resolved -Recurse -Force }
}
