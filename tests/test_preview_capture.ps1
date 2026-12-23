param([Parameter(Mandatory=$true)][string]$Image, [switch]$QualificationCube, [switch]$AsymmetricTetrahedron,
    [ValidateSet('runtime07','pinhole')][string]$Projection='runtime07')
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$path = [IO.Path]::GetFullPath($Image)
if ($QualificationCube -and $AsymmetricTetrahedron) { throw 'Select only one synthetic fixture' }
$tetra = $null
if ($AsymmetricTetrahedron) { $tetra = & (Join-Path $PSScriptRoot 'test_cooked_tetra_capture.ps1') -Image $path -Projection $Projection }
if ($QualificationCube) {
    $cube = [Drawing.Bitmap]::new($path)
    try {
        if ($cube.Width -ne 1280 -or $cube.Height -ne 720) { throw 'Unexpected cube viewport dimensions' }
        $left=1280; $right=0; $top=720; $bottom=0; $occupied=0
        for ($y=0; $y -lt 720; $y+=4) {
            for ($x=0; $x -lt 1280; $x+=4) {
                $p=$cube.GetPixel($x,$y)
                if (($p.R+$p.G+$p.B)/3 -gt 20) {
                    $occupied++; $left=[Math]::Min($left,$x); $right=[Math]::Max($right,$x)
                    $top=[Math]::Min($top,$y); $bottom=[Math]::Max($bottom,$y)
                }
            }
        }
        $area=$occupied/(320.0*180.0)
        if ($area -lt 0.02 -or $area -gt 0.08 -or $left -lt 500 -or $left -gt 570 -or $right -lt 710 -or $right -gt 780 -or $top -lt 170 -or $top -gt 240 -or $bottom -lt 370 -or $bottom -gt 440) { throw 'Cube silhouette/foreground bounds mismatch' }
        foreach ($probe in @(@(640,230),@(590,290),@(690,290))) {
            $p=$cube.GetPixel($probe[0],$probe[1])
            if (($p.R+$p.G+$p.B)/3 -lt 35) { throw 'Cube face probe is unlit or missing' }
        }
        foreach ($probe in @(@(400,300),@(880,300),@(640,120),@(640,500))) {
            $p=$cube.GetPixel($probe[0],$probe[1])
            if (($p.R+$p.G+$p.B)/3 -gt 5) { throw 'Cube exterior probe is not dark' }
        }
    } finally { $cube.Dispose() }
}
$receipt = Get-Content -LiteralPath ($path + '.json') -Raw | ConvertFrom-Json
if ($receipt.schema -ne 'uzasset-preview-capture-v1') { throw 'Unsupported capture receipt schema' }
if ($receipt.runtime_shutdown -ne 'complete' -or $receipt.runtime_module_lifetime -ne 'process') { throw 'Runtime lifecycle evidence missing' }
foreach ($kind in @('source','renderer')) {
    $inputPath = $receipt.($kind + '_path')
    if (-not $inputPath -or -not [IO.Path]::IsPathFullyQualified($inputPath)) { throw "Invalid $kind path" }
    $inputHash = (Get-FileHash -LiteralPath $inputPath -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($inputHash -ne $receipt.($kind + '_sha256')) { throw "$kind hash mismatch" }
}
if ($receipt.mesh_components -lt 1 -or $receipt.frame_index -lt 1) { throw 'No scene mesh/frame evidence' }
if ($receipt.runtime_errors.Count -gt 0) { throw 'Runtime reported errors; inspect receipt' }
$hash = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
if ($hash -ne $receipt.png_sha256) { throw 'PNG hash mismatch' }
$bitmap = [Drawing.Bitmap]::new($path)
try {
    if ($bitmap.Width -ne 1280 -or $bitmap.Height -ne 720) { throw 'Unexpected viewport dimensions' }
    $colors = [Collections.Generic.HashSet[int]]::new()
    $min = 255
    $max = 0
    for ($y=0; $y -lt $bitmap.Height; $y+=4) {
        for ($x=0; $x -lt $bitmap.Width; $x+=4) {
            $pixel = $bitmap.GetPixel($x,$y)
            [void]$colors.Add($pixel.ToArgb())
            $value = [int](($pixel.R + $pixel.G + $pixel.B) / 3)
            $min = [Math]::Min($min,$value)
            $max = [Math]::Max($max,$value)
        }
    }
    if ((-not $QualificationCube -and -not $AsymmetricTetrahedron -and $colors.Count -lt 32) -or ($max-$min) -lt 20) { throw 'Capture is blank or lacks contrast' }
    $scope = if ($QualificationCube) { 'Synthetic cube fixture only: silhouette, three lit face probes, dark exterior. Not an asset PBR gate.' } else { 'Nonblank pixels only; actual mesh appearance requires visual inspection.' }
    if ($AsymmetricTetrahedron) { $scope = "Synthetic tetrahedron projected silhouette only; $($tetra.Scope); not asset PBR acceptance." }
    [pscustomobject]@{ Width=$bitmap.Width; Height=$bitmap.Height; SampledColors=$colors.Count; LuminanceRange=($max-$min); PNG_SHA256=$hash; Tetrahedron=$tetra; Scope=$scope }
} finally {
    $bitmap.Dispose()
}
