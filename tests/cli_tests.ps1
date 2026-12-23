param([Parameter(Mandatory = $true)][string]$Exe)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$workRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))
$work = Join-Path $workRoot ([Guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($work) | Out-Null
$script:checks = 0

function Assert-True($Condition, [string]$Message) {
    if (-not $Condition) { throw "Assertion failed: $Message" }
    $script:checks++
}

function Assert-Near([double]$Actual, [double]$Expected, [double]$Tolerance, [string]$Message) {
    Assert-True ([double]::IsFinite($Actual) -and [Math]::Abs($Actual - $Expected) -le $Tolerance) "$Message ($Actual vs $Expected)"
}

function Invoke-Tool([string[]]$Arguments) {
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $Exe
    $info.UseShellExecute = $false
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.CreateNoWindow = $true
    foreach ($arg in $Arguments) { $info.ArgumentList.Add($arg) }
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = $info
    try {
        if (-not $process.Start()) { throw 'Could not start CLI' }
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit(30000)) {
            $process.Kill($true)
            $process.WaitForExit()
            throw 'CLI exceeded 30 second fixture timeout'
        }
        return @{ Code = $process.ExitCode; Out = $stdout.GetAwaiter().GetResult(); Err = $stderr.GetAwaiter().GetResult() }
    } finally { $process.Dispose() }
}

function Read-Report($Run, [int]$ExitCode) {
    Assert-True ($Run.Code -eq $ExitCode) "exit $ExitCode expected; got $($Run.Code): $($Run.Err)"
    $report = $Run.Out | ConvertFrom-Json
    Assert-True ($report.schema_version -eq 1) 'schema version'
    Assert-True ($report.operation -eq 'asset.inspect') 'operation identity'
    Assert-True ($report.operation_version -eq 1) 'operation version'
    Assert-True ($report.diagnostics_pass -is [bool]) 'typed diagnostic verdict'
    Assert-True (@($report.limitations).Count -gt 0) 'unchecked limits disclosed'
    return $report
}

function Assert-Error([string[]]$Arguments) {
    $run = Invoke-Tool $Arguments
    Assert-True ($run.Code -eq 1) "invalid input exits 1: $($Arguments -join ' '), got $($run.Code)"
    $errorObject = $run.Err | ConvertFrom-Json
    Assert-True ($null -ne $errorObject -and $errorObject -isnot [string]) 'structured JSON error'
}

# Fixture UVs are written as Blender UVs (bottom-left origin, the UDIM convention) and stored the way a glTF exporter
# stores them (v_file = 1 - v). asset.inspect reads TEXCOORD_0 back in the UDIM convention, like every operation, so
# a front-facing triangle with unmirrored Blender UVs has a positive signed UV area and its Blender UDIM tile.
function ConvertTo-GltfUv([single[]]$BlenderUv) {
    $stored = [single[]]::new($BlenderUv.Length)
    for ($i = 0; $i -lt $BlenderUv.Length; $i += 2) { $stored[$i] = $BlenderUv[$i]; $stored[$i + 1] = 1.0 - $BlenderUv[$i + 1] }
    return ,$stored
}

function New-Fixture([string]$Name, [switch]$MissingUv, [switch]$Flipped, [switch]$Duplicate, [switch]$EdgeTouch, [switch]$Triple,
                     [Nullable[double]]$QuadTileV = $null) {
    $positions = [single[]]@(0,0,0, 1,0,0, 0,1,0)
    $uvs = if ($Flipped) { [single[]]@(0,0, 0,1, 1,0) } else { [single[]]@(0,0, 1,0, 0,1) }
    if ($null -ne $QuadTileV) {
        # Unit quad facing +Z as two counter-clockwise triangles, Blender UVs filling the tile row starting at v = QuadTileV.
        $positions = [single[]]@(0,0,0, 1,0,0, 1,1,0, 0,0,0, 1,1,0, 0,1,0)
        $v0 = [double]$QuadTileV; $v1 = $v0 + 1.0
        $uvs = [single[]]@(0,$v0, 1,$v0, 1,$v1, 0,$v0, 1,$v1, 0,$v1)
    } elseif ($Triple) {
        $positions = [single[]]@($positions + $positions + $positions)
        $uvs = [single[]]@($uvs + $uvs + $uvs)
    } elseif ($Duplicate) {
        $positions = [single[]]@($positions + $positions)
        $uvs = [single[]]@($uvs + $uvs)
    } elseif ($EdgeTouch) {
        $positions = [single[]]@($positions + @(1,0,0, 1,1,0, 0,1,0))
        $uvs = [single[]]@($uvs + @(1,0, 1,1, 0,1))
    }
    $stream = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($stream)
    foreach ($value in $positions) { $writer.Write([single]$value) }
    $uvOffset = [int]$stream.Position
    foreach ($value in (ConvertTo-GltfUv $uvs)) { $writer.Write([single]$value) }
    $bytes = $stream.ToArray()
    $writer.Dispose()
    $stream.Dispose()
    $count = [int]($positions.Length / 3)
    $attributes = @{ POSITION = 0 }
    if (-not $MissingUv) { $attributes.TEXCOORD_0 = 1 }
    $doc = @{
        asset = @{ version = '2.0'; generator = 'Toolbox synthetic CLI test' }
        scene = 0; scenes = @(@{ nodes = @(0) }); nodes = @(@{ mesh = 0 })
        meshes = @(@{ primitives = @(@{ attributes = $attributes; mode = 4 }) })
        buffers = @(@{ byteLength = $bytes.Length; uri = 'data:application/octet-stream;base64,' + [Convert]::ToBase64String($bytes) })
        bufferViews = @(@{ buffer = 0; byteOffset = 0; byteLength = $uvOffset }, @{ buffer = 0; byteOffset = $uvOffset; byteLength = $bytes.Length - $uvOffset })
        accessors = @(@{ bufferView = 0; componentType = 5126; count = $count; type = 'VEC3'; min = @(0,0,0); max = @(1,1,0) }, @{ bufferView = 1; componentType = 5126; count = $count; type = 'VEC2' })
    }
    $path = Join-Path $work $Name
    Write-Fixture $path $doc
    return @{ Path = $path; Doc = $doc; Bytes = $bytes }
}

function Write-Fixture([string]$Path, $Document) {
    [IO.File]::WriteAllText($Path, ($Document | ConvertTo-Json -Depth 30), [Text.UTF8Encoding]::new($false))
}

function Write-Glb([string]$Path, $Fixture) {
    $doc = ($Fixture.Doc | ConvertTo-Json -Depth 30) | ConvertFrom-Json -AsHashtable
    $doc.buffers[0].Remove('uri')
    $json = [Text.Encoding]::UTF8.GetBytes(($doc | ConvertTo-Json -Depth 30 -Compress))
    $jsonSize = [int]([Math]::Ceiling($json.Length / 4.0) * 4)
    $binSize = [int]([Math]::Ceiling($Fixture.Bytes.Length / 4.0) * 4)
    $stream = [IO.File]::Create($Path)
    $writer = [IO.BinaryWriter]::new($stream)
    try {
        $writer.Write([uint32]0x46546C67); $writer.Write([uint32]2)
        $writer.Write([uint32](12 + 8 + $jsonSize + 8 + $binSize))
        $writer.Write([uint32]$jsonSize); $writer.Write([uint32]0x4E4F534A)
        $writer.Write([byte[]]$json)
        for ($i = $json.Length; $i -lt $jsonSize; $i++) { $writer.Write([byte]32) }
        $writer.Write([uint32]$binSize); $writer.Write([uint32]0x004E4942)
        $writer.Write([byte[]]$Fixture.Bytes)
        for ($i = $Fixture.Bytes.Length; $i -lt $binSize; $i++) { $writer.Write([byte]0) }
    } finally { $writer.Dispose(); $stream.Dispose() }
}

try {
    # Headless by default (owner 2026-10-21): no arguments prints usage and exits; no GUI process remains.
    $bare = Invoke-Tool @()
    Assert-True ($bare.Code -eq 0 -and $bare.Out -match 'headless' -and $bare.Out -match 'UzAsset3D workbench') 'No-argument startup prints usage and exits without opening the workbench'
    foreach ($flag in @('--version', '--help', '--licenses')) {
        $run = Invoke-Tool @($flag)
        Assert-True ($run.Code -eq 0 -and $run.Out.Trim().Length -gt 0) "$flag available"
    }
    Assert-Error @('workbench', '--unknown')
    Assert-Error @('workbench', '--renderer')
    Assert-Error @('workbench', '--renderer', 'relative.dll')
    Assert-Error @('workbench', 'first.glb', 'second.glb')
    $unicodeName = 'triangle with spaces ' + [char]0x00E7 + '.gltf'
    $base = New-Fixture $unicodeName
    $hash = (Get-FileHash -LiteralPath $base.Path -Algorithm SHA256).Hash.ToLowerInvariant()
    $report = Read-Report (Invoke-Tool @('inspect', $base.Path)) 0
    Assert-True $report.diagnostics_pass 'clean triangle passes'
    Assert-True (@($report.uv.faces).Count -eq 1) 'one triangle'
    Assert-Near $report.uv.faces[0].area_m2 0.5 1e-12 'physical triangle area'
    Assert-Near $report.uv.faces[0].signed_uv_area 0.5 1e-12 'UV triangle area'
    Assert-Near $report.uv.faces[0].density_px_cm 40.96 1e-8 'density in px/cm'
    Assert-Near $report.summary.total_area_m2 0.5 1e-12 'summary area'
    Assert-True (@($report.source_files | Where-Object { $_.sha256.ToLowerInvariant() -eq $hash }).Count -eq 1) 'source receipt SHA256 matches'
    Assert-True ((Get-FileHash -LiteralPath $base.Path).Hash.ToLowerInvariant() -eq $hash) 'source bytes unchanged'

    $rect = Read-Report (Invoke-Tool @('inspect', $base.Path, '--width', '2048', '--height', '4096', '--density-floor', '1')) 0
    Assert-Near $rect.uv.faces[0].density_px_cm (40.96 / [Math]::Sqrt(2)) 1e-8 'rectangular texture density'
    $scaled = New-Fixture 'scaled.gltf'
    $scaled.Doc.nodes[0].scale = @(2,1,1)
    Write-Fixture $scaled.Path $scaled.Doc
    $scaledReport = Read-Report (Invoke-Tool @('inspect', $scaled.Path, '--density-floor', '1')) 0
    Assert-Near $scaledReport.uv.faces[0].area_m2 1.0 1e-12 'node world scale evaluated'
    Assert-Near $scaledReport.uv.faces[0].density_px_cm (40.96 / [Math]::Sqrt(2)) 1e-8 'scaled density'
    $floor = Read-Report (Invoke-Tool @('inspect', $base.Path, '--density-floor', '50')) 2
    Assert-True (-not $floor.diagnostics_pass) 'density defect fails'
    Assert-Near $floor.summary.under_floor_area_m2 0.5 1e-12 'under-floor surface area'

    $flipped = New-Fixture 'flipped.gltf' -Flipped
    $flip = Read-Report (Invoke-Tool @('inspect', $flipped.Path)) 2
    Assert-True ($flip.uv.faces[0].signed_uv_area -lt 0 -and @($flip.uv.faces[0].issues).Count -gt 0) 'flipped UV identified'

    # Regression: a Blender-style quad exported in the glTF convention (v stored flipped) is not flipped and lands in
    # its Blender UDIM tile; asset.inspect and uv.islands share one loader and agree.
    Assert-True ($report.coordinate_contract.uv -match "v' = 1 - v") 'inspect declares the UDIM UV convention'
    foreach ($case in @(@{ V = 0.0; Udim = 1001 }, @{ V = 1.0; Udim = 1011 })) {
        $quad = New-Fixture "blender quad $($case.Udim).gltf" -QuadTileV $case.V
        $quadReport = Read-Report (Invoke-Tool @('inspect', $quad.Path)) 0
        $faces = @($quadReport.uv.faces)
        Assert-True ($faces.Count -eq 2) "quad $($case.Udim) has two triangles"
        Assert-True (@($faces | Where-Object { @($_.issues) -contains 'flipped_uv' }).Count -eq 0) "quad $($case.Udim) reports 0 flipped"
        Assert-True (@($faces | Where-Object { $_.signed_uv_area -le 0 }).Count -eq 0) "quad $($case.Udim) UV winding positive"
        Assert-True (@($faces | Where-Object { $_.udim -ne $case.Udim }).Count -eq 0) "quad lands in UDIM $($case.Udim)"
        Assert-True $quadReport.diagnostics_pass "quad $($case.Udim) passes"
        $islandsRun = Invoke-Tool @('uv-islands', $quad.Path)
        Assert-True ($islandsRun.Code -eq 0) "uv-islands on quad $($case.Udim) is clean: $($islandsRun.Err)"
        $islands = $islandsRun.Out | ConvertFrom-Json
        Assert-True ($islands.summary.flipped_triangles -eq 0 -and (@($islands.islands[0].udims) -join ',') -eq "$($case.Udim)") "uv-islands agrees on quad $($case.Udim)"
    }
    $duplicate = New-Fixture 'duplicate.gltf' -Duplicate
    $overlap = Read-Report (Invoke-Tool @('inspect', $duplicate.Path)) 2
    Assert-True (@($overlap.uv.overlaps).Count -eq 1) 'duplicate overlap pair emitted once'
    Assert-Near $overlap.uv.overlaps[0].area_uv2 0.5 1e-12 'overlap area'
    $touch = New-Fixture 'edge touch.gltf' -EdgeTouch
    $edge = Read-Report (Invoke-Tool @('inspect', $touch.Path)) 0
    Assert-True (@($edge.uv.overlaps).Count -eq 0) 'shared edge has no positive-area overlap'
    $missing = New-Fixture 'missing uv.gltf' -MissingUv
    $missingRun = Invoke-Tool @('inspect', $missing.Path)
    $missingReport = Read-Report $missingRun 2
    Assert-True (@($missingReport.uv.faces[0].issues) -contains 'missing_uv') 'missing UV issue identified'
    $triple = New-Fixture 'bounded overlap.gltf' -Triple
    $bounded = Read-Report (Invoke-Tool @('inspect', $triple.Path, '--max-overlap-candidates', '1')) 2
    Assert-True (-not $bounded.uv.overlap_complete) 'candidate cap reports incomplete'
    Assert-True (-not $bounded.diagnostics_pass) 'incomplete scan never passes'

    $glb = Join-Path $work 'triangle.glb'
    Write-Glb $glb $base
    $glbHash = (Get-FileHash -LiteralPath $glb).Hash
    $glbReport = Read-Report (Invoke-Tool @('inspect', $glb)) 0
    Assert-Near $glbReport.uv.faces[0].density_px_cm 40.96 1e-8 'GLB density'
    Assert-True ((Get-FileHash -LiteralPath $glb).Hash -eq $glbHash) 'GLB bytes unchanged'

    $output = Join-Path $work 'result with spaces.json'
    $saved = Invoke-Tool @('inspect', $base.Path, '--output', $output)
    Assert-True ($saved.Code -eq 0 -and (Test-Path -LiteralPath $output)) 'JSON output written'
    $null = $saved.Out | ConvertFrom-Json
    $savedReport = Get-Content -LiteralPath $output -Raw | ConvertFrom-Json
    Assert-True ($savedReport.operation -eq 'asset.inspect') 'saved report identity'
    $outputHash = (Get-FileHash -LiteralPath $output).Hash
    Assert-Error @('inspect', $base.Path, '--output', $output)
    Assert-True ((Get-FileHash -LiteralPath $output).Hash -eq $outputHash) 'existing output preserved'
    Assert-Error @('inspect', $base.Path, '--output', $base.Path)
    Assert-True ((Get-FileHash -LiteralPath $base.Path).Hash.ToLowerInvariant() -eq $hash) 'source cannot be overwritten'

    foreach ($args in @(
        @('inspect', (Join-Path $work 'absent.gltf')),
        @('inspect', $base.Path, '--width', '0'),
        @('inspect', $base.Path, '--height', '-1'),
        @('inspect', $base.Path, '--density-floor', 'NaN'),
        @('inspect', $base.Path, '--unknown-option'),
        @('inspect', $base.Path, '--width'),
        @('serve'),
        @('serve', '--root', $work, '--store', $work, '--port', '0'),
        @('serve', '--root', $work, '--root', $work),
        @('serve', '--token', 'must-not-accept-command-line-secrets'),
        @('mcp'),
        @('mcp', '--root', $work, '--store', $work, '--port', '48731'),
        @('mcp', '--root', $work, '--root', $work),
        @('preview', $base.Path),
        @('preview', $base.Path, '--renderer', 'missing.dll', '--frames', '10'),
        @('preview', $base.Path, '--renderer', 'missing.dll', '--capture', 'new.png', '--frames', '601')
    )) { Assert-Error $args }
    $bad = New-Fixture 'bad accessor.gltf'
    $bad.Doc.accessors[0].count = 9000
    Write-Fixture $bad.Path $bad.Doc
    Assert-Error @('inspect', $bad.Path)
    $short = New-Fixture 'short buffer.gltf'
    $short.Doc.buffers[0].uri = 'data:application/octet-stream;base64,AAAA'
    Write-Fixture $short.Path $short.Doc
    Assert-Error @('inspect', $short.Path)
    $deep = New-Fixture 'deep hierarchy.gltf'
    $deep.Doc.nodes = @(for ($i = 0; $i -lt 300; $i++) {
        if ($i -eq 299) { @{ mesh = 0 } } else { @{ children = @($i + 1) } }
    })
    Write-Fixture $deep.Path $deep.Doc
    $timer = [Diagnostics.Stopwatch]::StartNew()
    Assert-Error @('inspect', $deep.Path)
    $timer.Stop()
    Assert-True ($timer.Elapsed.TotalSeconds -lt 5) 'deep hierarchy rejected promptly'
    $cycle = New-Fixture 'cyclic hierarchy.gltf'
    $cycle.Doc.nodes = @(@{ children = @(1) }, @{ mesh = 0; children = @(0) })
    Write-Fixture $cycle.Path $cycle.Doc
    Assert-Error @('inspect', $cycle.Path)
    $skin = New-Fixture 'unsupported skin.gltf'
    $skin.Doc.nodes = @(@{ mesh = 0; skin = 0 }, @{})
    $skin.Doc.scenes[0].nodes = @(0,1)
    $skin.Doc.skins = @(@{ joints = @(1) })
    Write-Fixture $skin.Path $skin.Doc
    Assert-Error @('inspect', $skin.Path)
    $extension = New-Fixture 'required extension.gltf'
    $extension.Doc.extensionsUsed = @('UZ_test_unsupported')
    $extension.Doc.extensionsRequired = @('UZ_test_unsupported')
    Write-Fixture $extension.Path $extension.Doc
    Assert-Error @('inspect', $extension.Path)
    $external = New-Fixture 'external.gltf'
    [IO.File]::WriteAllBytes((Join-Path $work 'mesh data.bin'), $external.Bytes)
    $external.Doc.buffers[0].uri = 'mesh%20data.bin'
    Write-Fixture $external.Path $external.Doc
    $externalHash = (Get-FileHash -LiteralPath (Join-Path $work 'mesh data.bin')).Hash
    $externalReport = Read-Report (Invoke-Tool @('inspect', $external.Path)) 0
    Assert-True (@($externalReport.source_files).Count -eq 2) 'external buffer included in provenance'
    Assert-True ((Get-FileHash -LiteralPath (Join-Path $work 'mesh data.bin')).Hash -eq $externalHash) 'external buffer unchanged'
    [IO.Directory]::CreateDirectory((Join-Path $work 'nested')) | Out-Null
    $traversal = New-Fixture 'nested/traversal.gltf'
    [IO.File]::WriteAllBytes((Join-Path $work 'outside.bin'), $traversal.Bytes)
    $traversal.Doc.buffers[0].uri = '../outside.bin'
    Write-Fixture $traversal.Path $traversal.Doc
    Assert-Error @('inspect', $traversal.Path)
    Write-Output "CLI integration checks passed: $script:checks"
} finally {
    # Only this invocation's GUID directory may be removed, never the shared root.
    $resolved = [IO.Path]::GetFullPath($work)
    $prefix = $workRoot.TrimEnd([IO.Path]::DirectorySeparatorChar) + [IO.Path]::DirectorySeparatorChar
    if (-not $resolved.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase) -or
        [IO.Path]::GetFileName($resolved) -notmatch '^[0-9a-f]{32}$') {
        throw "Refusing cleanup outside owned test directory: $resolved"
    }
    if (Test-Path -LiteralPath $resolved) { Remove-Item -LiteralPath $resolved -Recurse -Force }
}
