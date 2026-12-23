param(
    [Parameter(Mandatory=$true)][string]$Exe,
    [Parameter(Mandatory=$true)][string]$Renderer,
    [string]$WorkRoot = '',
    [string]$CookFixture = '',
    [switch]$KeepEvidence
)
# GPU preview qualification against one trusted UzEngine runtime DLL (hidden captures, one process at a time):
# refusals before rendering (frames, renderer path, scene JSON, forbidden components, missing resident mesh, camera
# ambiguity, cook manifest coverage, destination aliases), the qualification cube capture, a cooked tetrahedron with
# the linked selection highlight, the reference comparison and determinism, and no publication on refusal.
# -WorkRoot: scratch folder (default Toolbox/out/test-work). -CookFixture: the asymmetric tetrahedron GLB written by
# cook_preview_tests.ps1 -FixtureOnly (default Toolbox/out/cook-fixture/asymmetric-tetrahedron.glb).
$ErrorActionPreference = 'Stop'
if (-not [IO.Path]::IsPathFullyQualified($Exe) -or -not [IO.Path]::IsPathFullyQualified($Renderer)) { throw 'Exe and Renderer must be absolute paths' }
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$Renderer = (Resolve-Path -LiteralPath $Renderer).Path
$root = if ($WorkRoot) { [IO.Path]::GetFullPath($WorkRoot) } else { [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work')) }
if (-not $CookFixture) { $CookFixture = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/cook-fixture/asymmetric-tetrahedron.glb')) }
$work = Join-Path $root ('preview-' + [guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($work) | Out-Null
Add-Type -AssemblyName System.Drawing
$clock = [Diagnostics.Stopwatch]::StartNew()
$checks = 0
$records = [Collections.Generic.List[object]]::new()
function Check([bool]$condition, [string]$name) { if (-not $condition) { throw "Assertion failed: $name" }; $script:checks++ }
function Invoke-Preview([string]$Name, [string[]]$Arguments, [bool]$Success, [int]$DeadlineMs = 0) {
    $remaining = 170000 - $clock.ElapsedMilliseconds
    if ($remaining -le 0) { throw 'Integration deadline exceeded' }
    if ($DeadlineMs -gt 0) { $remaining = [Math]::Min($remaining, $DeadlineMs) }
    $info = [Diagnostics.ProcessStartInfo]::new($Exe)
    $info.WorkingDirectory = $work
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    foreach ($argument in $Arguments) { $info.ArgumentList.Add($argument) }
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = $info
    $started = $false
    $duration = [Diagnostics.Stopwatch]::StartNew()
    try {
        if (-not $process.Start()) { throw "Launch failed: $Name" }
        $started = $true
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit([int]$remaining)) {
            $process.Kill($true)
            [void]$process.WaitForExit(5000)
            throw "Process deadline exceeded: $Name"
        }
        $out = $stdout.GetAwaiter().GetResult(); $err = $stderr.GetAwaiter().GetResult()
        $out | Set-Content -LiteralPath (Join-Path $work "$Name.stdout.log")
        $err | Set-Content -LiteralPath (Join-Path $work "$Name.stderr.log")
        [pscustomobject]@{Name=$Name; ExitCode=$process.ExitCode; NaturalExit=$true; ElapsedSeconds=$duration.Elapsed.TotalSeconds; PID=$process.Id} | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $work "$Name.process.json")
        if (($process.ExitCode -eq 0) -ne $Success) { throw "Unexpected exit $($process.ExitCode): $Name`n$err" }
        $script:checks++
        return @{ Code = $process.ExitCode; Out = $out; Err = $err; Seconds = $duration.Elapsed.TotalSeconds }
    } finally {
        if ($started -and -not $process.HasExited) { $process.Kill($true); [void]$process.WaitForExit(5000) }
        $process.Dispose()
    }
}
function Invoke-Refused([string]$Name, [string[]]$Arguments, [string]$Message, [string[]]$MustNotExist) {
    # A refusal before rendering: exit 1 within 15 s, the message on stderr, and none of the destinations created.
    $run = Invoke-Preview $Name $Arguments $false 15000
    Check ($run.Code -eq 1 -and $run.Err.Contains($Message)) "Refused ($Name): $Message [$($run.Err.Trim())]"
    foreach ($path in $MustNotExist) { Check (-not (Test-Path -LiteralPath $path)) "Nothing published ($Name): $([IO.Path]::GetFileName($path))" }
}
function Read-Scene([string]$Path) { return Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json -AsHashtable -Depth 32 }
function Write-Scene($Scene, [string]$Path) { $Scene | ConvertTo-Json -Depth 32 | Set-Content -LiteralPath $Path -Encoding utf8NoBOM }
try {
    $fixture = & (Join-Path $PSScriptRoot 'prepare_preview_fixture.ps1') -OutputDirectory $work
    $capture = Join-Path $work 'capture.png'
    $base = @('preview',$fixture.Path,'--renderer',$Renderer,'--capture',$capture)
    $null = Invoke-Preview 'frames-zero' ($base + @('--frames','0')) $false
    $null = Invoke-Preview 'relative-renderer' @('preview',$fixture.Path,'--renderer','renderer.dll','--capture',$capture) $false
    $null = Invoke-Preview 'missing-renderer' @('preview',$fixture.Path,'--renderer',(Join-Path $work 'missing.dll'),'--capture',$capture) $false
    $invalid = Join-Path $work 'invalid.uzscene'
    '{' | Set-Content -LiteralPath $invalid -Encoding utf8NoBOM
    $null = Invoke-Preview 'invalid-json' @('preview',$invalid,'--renderer',$Renderer,'--capture',$capture) $false
    foreach ($forbidden in @('script','prefab','skeletal_mesh')) {
        @{entities=@(@{components=@{$forbidden=@{}}})} | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $invalid -Encoding utf8NoBOM
        $null = Invoke-Preview "forbidden-$forbidden" @('preview',$invalid,'--renderer',$Renderer,'--capture',$capture) $false
    }
    if ((Test-Path -LiteralPath $capture) -or (Test-Path -LiteralPath ($capture + '.json'))) { throw 'Rejected inputs published capture files' }
    $missingScene = Read-Scene $fixture.Path
    $missingScene.entities += @{name='MissingResidentMesh';components=@{
        transform=@{position=@(0,0,0);scale=@(1,1,1)}
        mesh=@{asset='missing-resident.uzmesh'}
    }}
    $missingPath = Join-Path $work 'missing-resident.uzscene'
    Write-Scene $missingScene $missingPath
    $missingCapture = Join-Path $work 'missing-resident.png'
    # A referenced mesh file that does not exist beside the scene is refused before any rendering (resource gate).
    Invoke-Refused 'missing-resident' @('preview',$missingPath,'--renderer',$Renderer,'--capture',$missingCapture,'--frames','120') 'scene mesh is not a file beside the scene: missing-resident.uzmesh' @($missingCapture, ($missingCapture + '.json'))
    # Camera ambiguity is refused before rendering: two active cameras, no active camera.
    $twoCameras = Read-Scene $fixture.Path
    $twoCameras.entities += @{name='SecondCamera';components=@{transform=@{position=@(-3,3,2)};camera=@{fov=40;near=0.05;far=100;active=$true;look_at=@(0,0,0)}}}
    $twoPath = Join-Path $work 'two-cameras.uzscene'; Write-Scene $twoCameras $twoPath
    $twoCapture = Join-Path $work 'two-cameras.png'
    Invoke-Refused 'two-active-cameras' @('preview',$twoPath,'--renderer',$Renderer,'--capture',$twoCapture) 'exactly one active camera (found 2 active of 2)' @($twoCapture, ($twoCapture + '.json'))
    $noCamera = Read-Scene $fixture.Path
    foreach ($entity in $noCamera.entities) { if ($entity.components.ContainsKey('camera')) { $entity.components.camera.active = $false } }
    $nonePath = Join-Path $work 'no-active-camera.uzscene'; Write-Scene $noCamera $nonePath
    $noneCapture = Join-Path $work 'no-active-camera.png'
    Invoke-Refused 'no-active-camera' @('preview',$nonePath,'--renderer',$Renderer,'--capture',$noneCapture) 'exactly one active camera (found 0 active of 1)' @($noneCapture, ($noneCapture + '.json'))
    # Destination aliases are refused before rendering: difference = capture (also by case), difference = receipt.
    $aliasCapture = Join-Path $work 'alias.png'
    Invoke-Refused 'alias-difference-capture' @('preview',$fixture.Path,'--renderer',$Renderer,'--capture',$aliasCapture,'--reference',$fixture.Path,'--difference',$aliasCapture) 'name the same file' @($aliasCapture, ($aliasCapture + '.json'))
    Invoke-Refused 'alias-difference-case' @('preview',$fixture.Path,'--renderer',$Renderer,'--capture',$aliasCapture,'--reference',$fixture.Path,'--difference',(Join-Path $work 'ALIAS.PNG')) 'name the same file' @($aliasCapture, ($aliasCapture + '.json'))
    Invoke-Refused 'alias-difference-receipt' @('preview',$fixture.Path,'--renderer',$Renderer,'--capture',$aliasCapture,'--reference',$fixture.Path,'--difference',($aliasCapture + '.json')) 'name the same file' @($aliasCapture, ($aliasCapture + '.json'))
    # A reference that is not a PNG, and a difference without a reference, are refused before rendering.
    Invoke-Refused 'reference-not-png' @('preview',$fixture.Path,'--renderer',$Renderer,'--capture',$aliasCapture,'--reference',$fixture.Path) 'reference image is not a readable PNG' @($aliasCapture, ($aliasCapture + '.json'))
    $null = Invoke-Preview 'difference-without-reference' @('preview',$fixture.Path,'--renderer',$Renderer,'--capture',$aliasCapture,'--difference',(Join-Path $work 'd.png')) $false 15000
    Check (-not (Test-Path -LiteralPath $aliasCapture)) 'Refused options publish nothing'

    # ---- Qualification cube: the capture and its provenance ----
    $run = Invoke-Preview 'capture' ($base + @('--frames','120')) $true
    $receipt = Get-Content -LiteralPath ($capture + '.json') -Raw | ConvertFrom-Json
    $expected = @($receipt.mesh_readiness.expected_assets)
    $confirmed = @($receipt.mesh_readiness.confirmed_assets)
    if ($expected.Count -ne 1 -or $confirmed.Count -ne 1 -or $expected[0] -ne 'builtin:cube' -or $confirmed[0] -ne 'builtin:cube') { throw 'Cube capture lacks exact resident resource evidence' }
    $checks++
    Check (@($receipt.resources).Count -eq 1 -and $receipt.resources[0].asset -eq 'builtin:cube' -and $receipt.resources[0].kind -eq 'builtin') 'Cube receipt lists the builtin resource'
    Check ($null -eq $receipt.cook_manifest -and $receipt.viewport.width -eq 1280 -and $receipt.viewport.height -eq 720 -and $receipt.editor_overlays -eq $false) 'Cube receipt: no cook manifest, viewport size, no overlays'
    Check ($receipt.camera.entity -eq 'QualificationCamera' -and $receipt.camera.position[0] -eq 3 -and $receipt.camera.fov -eq 50 -and $receipt.camera.declared_cameras -eq 1) 'Cube receipt records the declared active camera'
    Check ($receipt.runtime_camera.entity -eq 'QualificationCamera' -and $receipt.runtime_camera.runtime_cameras -eq 1 -and [Math]::Abs($receipt.runtime_camera.fov - 50) -lt 1e-3 -and [Math]::Abs($receipt.runtime_camera.near - 0.05) -lt 1e-4 -and $receipt.runtime_camera.active -eq $true) 'Cube receipt reads back the runtime camera (fov, near, active; the 0.7 C ABI exposes no camera position)'
    Check ($null -eq $receipt.selection.entity_id -and @($receipt.selection.source_faces).Count -eq 0 -and $null -eq $receipt.comparison) 'Cube receipt: no selection, no comparison'
    # The cube silhouette bounds of test_preview_capture.ps1 are calibrated for the baseline runtime's w = depth + 1
    # projection; another runtime (the corrected candidate) is checked by the textured-quad cases below instead.
    $baselineRuntime = 'ca6b965b8b390cd13e59063f4ec29730d712797aa51de91e6c2d58d7ba5d1d57'
    $isBaseline = $receipt.renderer_sha256 -eq $baselineRuntime
    $pixels = if ($isBaseline) { & (Join-Path $PSScriptRoot 'test_preview_capture.ps1') -Image $capture -QualificationCube } else { 'cube bounds not checked: calibrated for the baseline projection' }
    if ((Get-FileHash -LiteralPath $fixture.Path -Algorithm SHA256).Hash.ToLowerInvariant() -ne $fixture.SHA256) { throw 'Source mutated' }
    $before = @((Get-FileHash -LiteralPath $capture).Hash,(Get-FileHash -LiteralPath ($capture + '.json')).Hash)
    $null = Invoke-Preview 'existing-output' ($base + @('--frames','1')) $false
    $after = @((Get-FileHash -LiteralPath $capture).Hash,(Get-FileHash -LiteralPath ($capture + '.json')).Hash)
    if (($before -join ',') -ne ($after -join ',')) { throw 'Existing output changed' }
    # An inactive first (root) camera and the active one nested under another entity: the receipt names the nested one.
    $nested = Read-Scene $fixture.Path
    foreach ($entity in $nested.entities) { if ($entity.components.ContainsKey('camera')) { $entity.components.camera.active = $false; $entity.name = 'InactiveCamera' } }
    $nested.entities[0].children = @(@{name='NestedActiveCamera';components=@{transform=@{position=@(3,3,2)};camera=@{fov=50;near=0.05;far=100;active=$true;look_at=@(0,0,0)}}})
    $nestedPath = Join-Path $work 'nested-camera.uzscene'; Write-Scene $nested $nestedPath
    $nestedCapture = Join-Path $work 'nested-camera.png'
    $null = Invoke-Preview 'nested-camera' @('preview',$nestedPath,'--renderer',$Renderer,'--capture',$nestedCapture,'--frames','30') $true
    $nestedReceipt = Get-Content -LiteralPath ($nestedCapture + '.json') -Raw | ConvertFrom-Json
    Check ($nestedReceipt.camera.entity -eq 'NestedActiveCamera' -and $nestedReceipt.camera.declared_cameras -eq 2 -and $nestedReceipt.runtime_camera.entity -eq 'NestedActiveCamera' -and $nestedReceipt.runtime_camera.runtime_cameras -eq 2) 'Receipt describes the nested active camera, not the inactive root one'
    Check ((Get-FileHash -LiteralPath $nestedCapture).Hash -eq (Get-FileHash -LiteralPath $capture).Hash) 'The nested active camera at the same place renders the same image'

    # ---- Cooked tetrahedron with the linked selection: provenance, highlight pixels, comparison, determinism ----
    if (-not (Test-Path -LiteralPath $CookFixture)) { throw "Cook fixture missing: $CookFixture (run cook_preview_tests.ps1 -FixtureOnly)" }
    $cook = Join-Path $work 'cook-selected'
    $cookRun = Invoke-Preview 'cook-selected' @('cook-preview',$CookFixture,'--output',$cook,'--select-face','3') $true 30000
    $manifest = Get-Content -LiteralPath (Join-Path $cook 'manifest.json') -Raw | ConvertFrom-Json
    $scenePath = Join-Path $cook 'scene.uzscene'
    $selected = Join-Path $work 'selected.png'
    $run = Invoke-Preview 'selected-capture' @('preview',$scenePath,'--renderer',$Renderer,'--capture',$selected,'--frames','120') $true
    $sel = Get-Content -LiteralPath ($selected + '.json') -Raw | ConvertFrom-Json
    Check ($sel.cook_manifest.sha256 -eq (Get-FileHash -LiteralPath (Join-Path $cook 'manifest.json') -Algorithm SHA256).Hash.ToLowerInvariant() -and $sel.cook_manifest.listed_outputs -eq 4) 'Receipt records the verified cook manifest'
    Check ($sel.cook_manifest.source_files[0].sha256 -eq (Get-FileHash -LiteralPath $CookFixture -Algorithm SHA256).Hash.ToLowerInvariant()) 'Receipt carries the source artifact hash through the manifest'
    Check (@($sel.cook_manifest.selection.source_faces) -join ',' -eq '3' -and @($sel.selection.source_faces) -join ',' -eq '3' -and $null -ne $sel.selection.entity_id) 'Receipt records the selected source face and its runtime entity'
    Check ($sel.cook_manifest.camera.preset -eq 'three-quarter' -and $sel.camera.entity -eq 'PreviewCamera' -and [Math]::Abs($sel.runtime_camera.fov - 50) -lt 1e-3) 'Receipt records the cooked camera preset and the runtime camera'
    $files = @($sel.resources | Where-Object { $_.kind -eq 'mesh' })
    Check ($files.Count -eq 3 -and @($sel.resources).Count -eq 3) 'Receipt lists the two material meshes and the selection mesh'
    foreach ($resource in $files) { Check ((Get-FileHash -LiteralPath $resource.path -Algorithm SHA256).Hash.ToLowerInvariant() -eq $resource.sha256 -and (Get-Item -LiteralPath $resource.path).Length -eq $resource.bytes) "Resource hash recorded: $($resource.asset)" }
    Check (@($sel.mesh_readiness.confirmed_assets).Count -eq 3) 'Every cooked mesh confirmed resident'
    # The highlighted face: the one visible face (source vertices 1, 2, 3) projected with the baseline runtime model
    # (w = depth + 1) must be cyan-tinted (G and B well above R), the exterior dark.
    $camera = @($sel.scene.entities | Where-Object { $_.components.camera })[0].components
    function Vec($a) { return [Numerics.Vector3]::new($a[0],$a[1],$a[2]) }
    $eye = Vec $camera.transform.position
    $forward = [Numerics.Vector3]::Normalize((Vec $camera.camera.look_at) - $eye)
    $right = [Numerics.Vector3]::Normalize([Numerics.Vector3]::Cross([Numerics.Vector3]::UnitZ, $forward))
    $up = [Numerics.Vector3]::Cross($forward, $right)
    $scale = 360 / [Math]::Tan($camera.camera.fov * [Math]::PI / 360)
    $offset = if ($sel.renderer_sha256 -eq $baselineRuntime) { 1.0 } else { 0.0 }
    # Source vertices 1, 2, 3 of the tetrahedron in the engine basis of the det -1 mapping engine(x, y, z) = gltf(z, -x, y).
    $vertices = @(@(-2.5,-3.75,1.25), @(-2.5,-0.75,7.25), @(-0.5,-1.125,2.25))
    $points = @(foreach ($v in $vertices) { $d = (Vec $v) - $eye; $w = [Numerics.Vector3]::Dot($d, $forward) + $offset; ,@((640 + [Numerics.Vector3]::Dot($d, $right) * $scale / $w), (360 - [Numerics.Vector3]::Dot($d, $up) * $scale / $w)) })
    $bitmap = [Drawing.Bitmap]::new($selected)
    $inside = 0; $cyan = 0; $outside = 0; $outsideBright = 0; $sumR = 0; $sumG = 0; $sumB = 0
    try {
        for ($y = 0; $y -lt 720; $y += 2) { for ($x = 0; $x -lt 1280; $x += 2) {
            $signs = @(); $edge = [double]::PositiveInfinity
            for ($i = 0; $i -lt 3; $i++) { $a = $points[$i]; $b = $points[($i+1)%3]; $dx = $b[0]-$a[0]; $dy = $b[1]-$a[1]; $cr = $dx*($y-$a[1])-$dy*($x-$a[0]); $signs += ($cr -ge 0); $edge = [Math]::Min($edge, [Math]::Abs($cr)/[Math]::Sqrt($dx*$dx+$dy*$dy)) }
            if ($edge -lt 3) { continue }
            $p = $bitmap.GetPixel($x, $y)
            if ($signs[0] -eq $signs[1] -and $signs[1] -eq $signs[2]) { $inside++; $sumR += $p.R; $sumG += $p.G; $sumB += $p.B; if ($p.G -gt $p.R + 25 -and $p.B -gt $p.R + 20) { $cyan++ } }
            else { $outside++; if (($p.R+$p.G+$p.B)/3 -gt 5) { $outsideBright++ } }
        }}
    } finally { $bitmap.Dispose() }
    $records.Add(@{Case='selection-highlight'; InteriorSamples=$inside; CyanSamples=$cyan; MeanRGB=@([int]($sumR/[Math]::Max(1,$inside)),[int]($sumG/[Math]::Max(1,$inside)),[int]($sumB/[Math]::Max(1,$inside))); ExteriorSamples=$outside; ExteriorBright=$outsideBright})
    Check ($inside -gt 1000 -and $cyan -ge 0.9 * $inside) "Selected face renders in the UV view's highlight hue ($cyan of $inside interior samples cyan; mean RGB $($records[-1].MeanRGB -join ','))"
    Check ($outsideBright -eq 0) "Exterior stays dark with the selection entity ($outsideBright bright of $outside)"
    # Determinism and the reference comparison: a second capture equals the first byte for byte.
    $second = Join-Path $work 'selected-second.png'; $difference = Join-Path $work 'selected-difference.png'
    $null = Invoke-Preview 'selected-compare' @('preview',$scenePath,'--renderer',$Renderer,'--capture',$second,'--frames','120','--reference',$selected,'--difference',$difference) $true
    $cmp = (Get-Content -LiteralPath ($second + '.json') -Raw | ConvertFrom-Json).comparison
    Check ($cmp.mismatching_pixels -eq 0 -and $cmp.compared_pixels -eq 921600 -and $cmp.max_abs_difference -eq 0 -and $null -eq $cmp.mismatch_box) 'A repeated capture of the same scene is identical (comparison 0 mismatches)'
    Check ($cmp.reference_sha256 -eq (Get-FileHash -LiteralPath $selected -Algorithm SHA256).Hash.ToLowerInvariant() -and (Test-Path -LiteralPath $difference) -and $cmp.difference_sha256 -eq (Get-FileHash -LiteralPath $difference -Algorithm SHA256).Hash.ToLowerInvariant()) 'Comparison records the reference hash and the published difference image'
    Check ((Get-FileHash -LiteralPath $second).Hash -eq (Get-FileHash -LiteralPath $selected).Hash) 'Second capture PNG is byte-identical'
    # A different reference (the cube) measures a real difference.
    $third = Join-Path $work 'selected-vs-cube.png'
    $null = Invoke-Preview 'selected-vs-cube' @('preview',$scenePath,'--renderer',$Renderer,'--capture',$third,'--frames','30','--reference',$capture,'--tolerance','8') $true
    $cmp2 = (Get-Content -LiteralPath ($third + '.json') -Raw | ConvertFrom-Json).comparison
    Check ($cmp2.mismatching_pixels -gt 10000 -and $cmp2.mismatch_fraction -gt 0.01 -and $cmp2.mismatch_box.right -gt $cmp2.mismatch_box.left -and $cmp2.tolerance -eq 8) "A different reference is measured as different ($($cmp2.mismatching_pixels) pixels)"
    # ---- Material views (phase18 1.4): textured quad seen from the front camera, untextured vs the source material ----
    # A unit quad facing glTF +Z, base colour quadrants red (top-left), green, blue, white (bottom-right). The capture
    # must read like Blender (red top-left: no mirror), the untextured cook uniform grey, the runtime must report the
    # texture upload, and a normal map tilted toward +u must shade like the quad tilted toward glTF +X (and -u like -X).
    function New-PngBytes([int]$W, [int]$H, [scriptblock]$Pixel) {
        $bitmap = [Drawing.Bitmap]::new($W, $H, [Drawing.Imaging.PixelFormat]::Format24bppRgb)
        try { for ($y = 0; $y -lt $H; $y++) { for ($x = 0; $x -lt $W; $x++) { $bitmap.SetPixel($x, $y, (& $Pixel $x $y)) } }; $s = [IO.MemoryStream]::new(); $bitmap.Save($s, [Drawing.Imaging.ImageFormat]::Png); return ,$s.ToArray() } finally { $bitmap.Dispose() }
    }
    function Write-TexturedQuad([string]$Path, [byte[][]]$Images, [string]$MaterialJson, [double]$TiltDeg = 0) {
        $ct = [Math]::Cos($TiltDeg * [Math]::PI / 180); $st = [Math]::Sin($TiltDeg * [Math]::PI / 180)
        $bin = [Collections.Generic.List[byte]]::new(); $w = [IO.BinaryWriter]::new([IO.MemoryStream]::new())
        foreach ($p in @(@(-0.5,-0.5), @(0.5,-0.5), @(0.5,0.5), @(-0.5,0.5))) { $w.Write([single]($p[0] * $ct)); $w.Write([single]$p[1]); $w.Write([single](-$p[0] * $st)) }
        foreach ($v in [single[]]@(0,1, 1,1, 1,0, 0,0)) { $w.Write($v) }
        foreach ($i in [uint16[]]@(0,1,2, 0,2,3)) { $w.Write($i) }
        $w.Flush(); $bin.AddRange($w.BaseStream.ToArray()); $w.Dispose()
        $views = @('{"buffer":0,"byteOffset":0,"byteLength":48}', '{"buffer":0,"byteOffset":48,"byteLength":32}', '{"buffer":0,"byteOffset":80,"byteLength":12}')
        $imagesJson = @(); $texturesJson = @()
        for ($k = 0; $k -lt $Images.Count; $k++) {
            while ($bin.Count % 4) { $bin.Add(0) }
            $views += '{"buffer":0,"byteOffset":' + $bin.Count + ',"byteLength":' + $Images[$k].Length + '}'
            $imagesJson += '{"bufferView":' + (3 + $k) + ',"mimeType":"image/png"}'; $texturesJson += '{"source":' + $k + '}'
            $bin.AddRange($Images[$k])
        }
        while ($bin.Count % 4) { $bin.Add(0) }
        $z = [Math]::Abs(0.5 * $st)
        $json = '{"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],"meshes":[{"primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":1},"indices":2,"material":0,"mode":4}]}],"materials":[' + $MaterialJson + '],"textures":[' + ($texturesJson -join ',') + '],"images":[' + ($imagesJson -join ',') + '],"buffers":[{"byteLength":' + $bin.Count + '}],"bufferViews":[' + ($views -join ',') + '],"accessors":[{"bufferView":0,"componentType":5126,"count":4,"type":"VEC3","min":[' + (-0.5 * $ct) + ',-0.5,' + (-$z) + '],"max":[' + (0.5 * $ct) + ',0.5,' + $z + ']},{"bufferView":1,"componentType":5126,"count":4,"type":"VEC2"},{"bufferView":2,"componentType":5123,"count":6,"type":"SCALAR"}]}'
        $jsonBytes = [Text.Encoding]::UTF8.GetBytes($json.PadRight([int]([Math]::Ceiling($json.Length / 4.0) * 4)))
        $f = [IO.File]::Open($Path, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write); $bw = [IO.BinaryWriter]::new($f)
        try {
            foreach ($v in [uint32[]]@(0x46546C67, 2, (28 + $jsonBytes.Length + $bin.Count), $jsonBytes.Length, 0x4E4F534A)) { $bw.Write($v) }
            $bw.Write($jsonBytes); $bw.Write([uint32]$bin.Count); $bw.Write([uint32]0x004E4942); $bw.Write($bin.ToArray())
        } finally { $bw.Dispose(); $f.Dispose() }
    }
    function Sample-Rgb([string]$Png, [int]$Cx, [int]$Cy) {
        $bitmap = [Drawing.Bitmap]::new($Png)
        try { $r = 0; $g = 0; $b = 0; $n = 0; for ($y = $Cy - 3; $y -le $Cy + 3; $y++) { for ($x = $Cx - 3; $x -le $Cx + 3; $x++) { $p = $bitmap.GetPixel($x, $y); $r += $p.R; $g += $p.G; $b += $p.B; $n++ } }; return @([int]($r / $n), [int]($g / $n), [int]($b / $n)) } finally { $bitmap.Dispose() }
    }
    function Hue([int[]]$C) {
        if ($C[0] -gt 60 -and $C[0] -gt $C[1] + 40 -and $C[0] -gt $C[2] + 40) { return 'red' }
        if ($C[1] -gt 60 -and $C[1] -gt $C[0] + 40 -and $C[1] -gt $C[2] + 40) { return 'green' }
        if ($C[2] -gt 60 -and $C[2] -gt $C[0] + 40 -and $C[2] -gt $C[1] + 40) { return 'blue' }
        if ([Math]::Min($C[0], [Math]::Min($C[1], $C[2])) -gt 60 -and ([Math]::Max($C[0], [Math]::Max($C[1], $C[2])) - [Math]::Min($C[0], [Math]::Min($C[1], $C[2]))) -lt 20) { return 'white' }
        return 'other'
    }
    $quadBase = New-PngBytes 64 64 { param($x, $y) if ($y -lt 32) { if ($x -lt 32) { [Drawing.Color]::FromArgb(255,0,0) } else { [Drawing.Color]::FromArgb(0,255,0) } } else { if ($x -lt 32) { [Drawing.Color]::FromArgb(0,0,255) } else { [Drawing.Color]::FromArgb(255,255,255) } } }
    $quadWhite = New-PngBytes 8 8 { param($x, $y) [Drawing.Color]::FromArgb(255,255,255) }
    $tiltPlus = New-PngBytes 8 8 { param($x, $y) [Drawing.Color]::FromArgb(218,128,218) }
    $tiltMinus = New-PngBytes 8 8 { param($x, $y) [Drawing.Color]::FromArgb(37,128,218) }
    $dielectric = '"pbrMetallicRoughness":{"baseColorTexture":{"index":0},"metallicFactor":0,"roughnessFactor":1}'
    $quadCases = [ordered]@{
        untextured = @{ Images = @(,$quadBase); Material = '{' + $dielectric + '}'; Channel = 'none'; Tilt = 0 }
        textured   = @{ Images = @(,$quadBase); Material = '{' + $dielectric + '}'; Channel = 'material'; Tilt = 0 }
        mapPlus    = @{ Images = @($quadWhite, $tiltPlus); Material = '{' + $dielectric + ',"normalTexture":{"index":1}}'; Channel = 'material'; Tilt = 0 }
        mapMinus   = @{ Images = @($quadWhite, $tiltMinus); Material = '{' + $dielectric + ',"normalTexture":{"index":1}}'; Channel = 'material'; Tilt = 0 }
        geoPlus    = @{ Images = @(,$quadWhite); Material = '{' + $dielectric + '}'; Channel = 'material'; Tilt = 45 }
        geoMinus   = @{ Images = @(,$quadWhite); Material = '{' + $dielectric + '}'; Channel = 'material'; Tilt = -45 }
        # Features the view does not render: a BLEND, double-sided material is drawn opaque, and says so per artifact.
        notices    = @{ Images = @(,$quadBase); Material = '{' + $dielectric + ',"alphaMode":"BLEND","doubleSided":true}'; Channel = 'material'; Tilt = 0 }
    }
    $quadResults = @{}
    foreach ($name in $quadCases.Keys) {
        $case = $quadCases[$name]
        $glb = Join-Path $work "quad-$name.glb"; Write-TexturedQuad $glb $case.Images $case.Material $case.Tilt
        $quadCook = Join-Path $work "cook-quad-$name"
        $null = Invoke-Preview "cook-quad-$name" @('cook-preview', $glb, '--output', $quadCook, '--camera', 'front', '--channel', $case.Channel) $true 30000
        $quadPng = Join-Path $work "quad-$name.png"
        $null = Invoke-Preview "quad-$name" @('preview', (Join-Path $quadCook 'scene.uzscene'), '--renderer', $Renderer, '--capture', $quadPng, '--frames', '60') $true
        $quadReceipt = Get-Content -LiteralPath ($quadPng + '.json') -Raw | ConvertFrom-Json
        $quadResults[$name] = @{ TL = Sample-Rgb $quadPng 590 310; TR = Sample-Rgb $quadPng 690 310; BL = Sample-Rgb $quadPng 590 410; BR = Sample-Rgb $quadPng 690 410
            Receipt = $quadReceipt }
    }
    $untextured = $quadResults['untextured']; $textured = $quadResults['textured']
    $records.Add(@{ Case = 'textured-quad'; Untextured = @($untextured.TL, $untextured.TR, $untextured.BL, $untextured.BR); Textured = @($textured.TL, $textured.TR, $textured.BL, $textured.BR)
        MapPlus = $quadResults['mapPlus'].TL; MapMinus = $quadResults['mapMinus'].TL; GeoPlus = $quadResults['geoPlus'].TL; GeoMinus = $quadResults['geoMinus'].TL })
    $uniform = @($untextured.TL, $untextured.TR, $untextured.BL, $untextured.BR) | Where-Object { [Math]::Abs($_[0] - $untextured.TL[0]) -le 2 -and [Math]::Abs($_[1] - $_[0]) -le 2 -and [Math]::Abs($_[2] - $_[0]) -le 2 }
    Check (@($uniform).Count -eq 4 -and $untextured.TL[0] -gt 20) "Untextured quad is one lit neutral grey in all four quadrants ($($untextured.TL -join ','))"
    Check ((Hue $textured.TL) -eq 'red' -and (Hue $textured.TR) -eq 'green' -and (Hue $textured.BL) -eq 'blue' -and (Hue $textured.BR) -eq 'white') "Textured quad reads unmirrored from the front: red $($textured.TL -join ','), green $($textured.TR -join ','), blue $($textured.BL -join ','), white $($textured.BR -join ',')"
    Check (@($untextured.Receipt.mesh_readiness.expected_textures).Count -eq 0 -and @($textured.Receipt.mesh_readiness.confirmed_textures) -join ',' -eq 'image-0000.png' -and @($textured.Receipt.mesh_readiness.uploaded_texture_events) -contains 'image-0000.png') 'The runtime reports the albedo texture upload; the untextured cook expects none'
    Check (@($textured.Receipt.resources | Where-Object { $_.kind -eq 'texture' -and $_.asset -eq 'image-0000.png' }).Count -eq 1 -and $textured.Receipt.cook_manifest.listed_outputs -eq 3) 'Texture listed as a hashed resource and covered by the cook manifest'
    Check (@($quadResults['mapPlus'].Receipt.mesh_readiness.confirmed_textures) -contains 'image-0001-normal.png') 'The runtime reports the normal map upload'
    # Rendering assumptions and per-artifact notices travel from the cook manifest into the capture receipt.
    $assume = $textured.Receipt.rendering_assumptions
    Check ($assume.texture_colour_spaces -match 'sRGB' -and $assume.texture_sampling -match 'anisotropic' -and $assume.faces -match 'back faces' -and $assume.output -match 'post-processing' -and $assume.cook.sampling -match 'static sampler' -and $assume.material_notices -eq 0 -and @($textured.Receipt.cook_manifest.notices).Count -eq 0) 'Receipt states the runtime and cook rendering assumptions; a plain material has no notices'
    Check ($null -eq $untextured.Receipt.rendering_assumptions.cook -and $untextured.Receipt.rendering_assumptions.material_notices -eq 0 -and $untextured.Receipt.rendering_assumptions.texture_sampling -match 'anisotropic') 'The diagnostic view states only the runtime assumptions'
    $noticed = $quadResults['notices']
    $kinds = @($noticed.Receipt.cook_manifest.notices | ForEach-Object { $_.kind }) -join ','
    Check ($kinds -eq 'alpha_mode,double_sided' -and $noticed.Receipt.rendering_assumptions.material_notices -eq 2 -and @($noticed.Receipt.cook_manifest.notices)[0].detail -match 'BLEND is not rendered') "Receipt lists the BLEND and double-sided notices of material 0 ($kinds)"
    Check ((Hue $noticed.TL) -eq 'red' -and (Hue $noticed.BR) -eq 'white') "The BLEND material is drawn opaque, as its notice says (red $($noticed.TL -join ','), white $($noticed.BR -join ','))"
    $lum = { param($c) ($c[0] + $c[1] + $c[2]) / 3.0 }
    $mapDelta = (& $lum $quadResults['mapPlus'].TL) - (& $lum $quadResults['mapMinus'].TL)
    $geoDelta = (& $lum $quadResults['geoPlus'].TL) - (& $lum $quadResults['geoMinus'].TL)
    Check ([Math]::Abs($mapDelta) -gt 30 -and [Math]::Abs($geoDelta) -gt 30 -and [Math]::Sign($mapDelta) -eq [Math]::Sign($geoDelta)) "Normal map tilt toward +u shades like a geometric tilt toward glTF +X (map +/- $(& $lum $quadResults['mapPlus'].TL)/$(& $lum $quadResults['mapMinus'].TL), geometry +/- $(& $lum $quadResults['geoPlus'].TL)/$(& $lum $quadResults['geoMinus'].TL))"
    # A reference of another size is refused before rendering.
    $small = Join-Path $work 'small.png'
    $bmp = [Drawing.Bitmap]::new(8, 8); try { $bmp.Save($small, [Drawing.Imaging.ImageFormat]::Png) } finally { $bmp.Dispose() }
    $sizeCapture = Join-Path $work 'size-mismatch.png'
    $sizeRun = Invoke-Preview 'reference-size' @('preview',$scenePath,'--renderer',$Renderer,'--capture',$sizeCapture,'--frames','30','--reference',$small) $false
    Check ($sizeRun.Err.Contains('reference size 8x8 differs from the capture') -and -not (Test-Path -LiteralPath $sizeCapture) -and -not (Test-Path -LiteralPath ($sizeCapture + '.json'))) 'A reference of another size publishes nothing'
    # Cook manifest coverage: a mesh the scene references but the manifest does not list is refused; a manifest
    # beside a different scene with the same basename is refused; a tampered mesh is refused.
    $omitted = Join-Path $work 'cook-omitted'
    Copy-Item -LiteralPath $cook -Destination $omitted -Recurse
    Copy-Item -LiteralPath (Join-Path $omitted 'mesh-0000.uzmesh') -Destination (Join-Path $omitted 'extra.uzmesh')
    $omittedScene = Read-Scene (Join-Path $omitted 'scene.uzscene')
    $omittedScene.entities += @{name='Extra';components=@{transform=@{position=@(0,0,0);rotation=@(0,0,0);scale=@(1,1,1)};mesh=@{asset='extra.uzmesh'}}}
    Write-Scene $omittedScene (Join-Path $omitted 'scene.uzscene')
    $omittedCapture = Join-Path $work 'omitted.png'
    Invoke-Refused 'manifest-omitted-mesh' @('preview',(Join-Path $omitted 'scene.uzscene'),'--renderer',$Renderer,'--capture',$omittedCapture) 'cook manifest does not match the cooked file scene.uzscene' @($omittedCapture, ($omittedCapture + '.json'))
    $m = Get-Content -LiteralPath (Join-Path $omitted 'manifest.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 32
    foreach ($o in $m.outputs) { if ($o.file -eq 'scene.uzscene') { $o.sha256 = (Get-FileHash -LiteralPath (Join-Path $omitted 'scene.uzscene') -Algorithm SHA256).Hash.ToLowerInvariant() } }
    $m | ConvertTo-Json -Depth 32 | Set-Content -LiteralPath (Join-Path $omitted 'manifest.json') -Encoding utf8NoBOM
    Invoke-Refused 'manifest-omitted-mesh-rehashed' @('preview',(Join-Path $omitted 'scene.uzscene'),'--renderer',$Renderer,'--capture',$omittedCapture) 'scene references a resource the cook manifest does not list: extra.uzmesh' @($omittedCapture, ($omittedCapture + '.json'))
    $sameName = Join-Path $work 'cook-same-basename'
    [IO.Directory]::CreateDirectory($sameName) | Out-Null
    Copy-Item -LiteralPath (Join-Path $cook 'manifest.json') -Destination (Join-Path $sameName 'manifest.json')
    Copy-Item -LiteralPath $fixture.Path -Destination (Join-Path $sameName 'scene.uzscene')   # a different scene, same basename
    $sameCapture = Join-Path $work 'same-basename.png'
    Invoke-Refused 'manifest-other-scene' @('preview',(Join-Path $sameName 'scene.uzscene'),'--renderer',$Renderer,'--capture',$sameCapture) 'cook manifest lists a file that is not beside the scene' @($sameCapture, ($sameCapture + '.json'))
    foreach ($meshFile in @('mesh-0000.uzmesh','mesh-0001.uzmesh','selection.uzmesh')) { Copy-Item -LiteralPath (Join-Path $cook $meshFile) -Destination (Join-Path $sameName $meshFile) }
    Invoke-Refused 'manifest-other-scene-meshes' @('preview',(Join-Path $sameName 'scene.uzscene'),'--renderer',$Renderer,'--capture',$sameCapture) 'cook manifest does not match the cooked file scene.uzscene' @($sameCapture, ($sameCapture + '.json'))
    $tampered = Join-Path $work 'cook-tampered'
    Copy-Item -LiteralPath $cook -Destination $tampered -Recurse
    [IO.File]::AppendAllText((Join-Path $tampered 'selection.uzmesh'), 'x')
    $tamperedCapture = Join-Path $work 'tampered.png'
    Invoke-Refused 'manifest-tampered-mesh' @('preview',(Join-Path $tampered 'scene.uzscene'),'--renderer',$Renderer,'--capture',$tamperedCapture) 'cook manifest does not match the cooked file selection.uzmesh' @($tamperedCapture, ($tamperedCapture + '.json'))
    Check ((Get-FileHash -LiteralPath $CookFixture -Algorithm SHA256).Hash.ToLowerInvariant() -eq $manifest.source.files[0].sha256) 'Cook fixture unchanged'
    $records | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $work 'records.json')
    [pscustomobject]@{ Checks=$checks; ElapsedSeconds=$clock.Elapsed.TotalSeconds; Capture=$capture; Pixels=$pixels; Records=$records; EvidenceKept=[bool]$KeepEvidence; Evidence=$work }
} finally {
    if (-not $KeepEvidence) {
        $resolved = [IO.Path]::GetFullPath($work)
        if (-not $resolved.StartsWith($root + [IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase)) { throw 'Cleanup path outside test root' }
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
