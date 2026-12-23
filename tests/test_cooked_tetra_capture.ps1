param([Parameter(Mandatory=$true)][string]$Image, [ValidateSet('runtime07','pinhole')][string]$Projection='runtime07')
$ErrorActionPreference='Stop'
Add-Type -AssemblyName System.Drawing
$path=[IO.Path]::GetFullPath($Image)
$receipt=Get-Content -LiteralPath ($path+'.json') -Raw | ConvertFrom-Json
# The projection model is tied to the renderer identity, never to its version string (0.7.0 in both builds).
# runtime07: the baseline runtime, whose Mat4::Perspective kept identity _44=1, so clip w=depth+1 (projection defect).
# pinhole: a runtime with the corrected projection (_44=0), clip w=depth; it can never be the baseline DLL.
$baselineRuntime='ca6b965b8b390cd13e59063f4ec29730d712797aa51de91e6c2d58d7ba5d1d57'
if($Projection -eq 'runtime07' -and $receipt.renderer_sha256 -ne $baselineRuntime){throw 'runtime07 expectation needs the baseline runtime DLL'}
if($Projection -eq 'pinhole' -and $receipt.renderer_sha256 -eq $baselineRuntime){throw 'The baseline runtime DLL has the w=depth+1 defect; pinhole needs the corrected candidate'}
$camera=@($receipt.scene.entities | Where-Object { $_.components.camera })[0].components
function Vec($a) { return [Numerics.Vector3]::new($a[0],$a[1],$a[2]) }
$eye=Vec $camera.transform.position
$forward=[Numerics.Vector3]::Normalize((Vec $camera.camera.look_at)-$eye)
$right=[Numerics.Vector3]::Normalize([Numerics.Vector3]::Cross([Numerics.Vector3]::UnitZ,$forward))
$up=[Numerics.Vector3]::Cross($forward,$right)
$scale=360/[Math]::Tan($camera.camera.fov*[Math]::PI/360)
$vertices=@(@(-2.5,-3.75,1.25),@(-2.5,-0.75,7.25),@(-0.5,-1.125,2.25))
$depths=@(foreach($v in $vertices){[Numerics.Vector3]::Dot((Vec $v)-$eye,$forward)})
function Project([double]$Offset) {
    return @(foreach($v in $vertices) {
        $delta=(Vec $v)-$eye
        $w=[Numerics.Vector3]::Dot($delta,$forward)+$Offset
        ,@((640+[Numerics.Vector3]::Dot($delta,$right)*$scale/$w),(360-[Numerics.Vector3]::Dot($delta,$up)*$scale/$w))
    })
}
function Compare-Silhouette($Bitmap, $Points) {
    $inside=0; $outside=0; $bad=0
    for($y=0;$y -lt 720;$y+=4){
        for($x=0;$x -lt 1280;$x+=4){
            $signs=@(); $edgeDistance=[double]::PositiveInfinity
            for($i=0;$i -lt 3;$i++){
                $a=$Points[$i]; $b=$Points[($i+1)%3]
                $dx=$b[0]-$a[0]; $dy=$b[1]-$a[1]
                $cross=$dx*($y-$a[1])-$dy*($x-$a[0])
                $signs+=($cross -ge 0)
                $edgeDistance=[Math]::Min($edgeDistance,[Math]::Abs($cross)/[Math]::Sqrt($dx*$dx+$dy*$dy))
            }
            if($edgeDistance -lt 3){continue}
            $isInside=($signs[0] -eq $signs[1] -and $signs[1] -eq $signs[2])
            $pixel=$Bitmap.GetPixel($x,$y)
            $luma=($pixel.R+$pixel.G+$pixel.B)/3
            if($isInside){$inside++; if($luma -lt 25){$bad++}}
            else{$outside++; if($luma -gt 5){$bad++}}
        }
    }
    return [pscustomobject]@{Inside=$inside; Outside=$outside; Bad=$bad}
}
$offset=if($Projection -eq 'runtime07'){1.0}else{0.0}
$points=Project $offset
$rival=Project (1.0-$offset)
$bitmap=[Drawing.Bitmap]::new($path)
try {
    if($bitmap.Width -ne 1280 -or $bitmap.Height -ne 720){throw 'Unexpected tetra viewport dimensions'}
    $selected=Compare-Silhouette $bitmap $points
    $other=Compare-Silhouette $bitmap $rival
    if($selected.Inside -lt 1000 -or $selected.Outside -lt 40000 -or $selected.Bad -gt 3){throw "Tetra projected silhouette mismatch ($Projection): inside=$($selected.Inside) outside=$($selected.Outside) bad=$($selected.Bad)"}
    # The vertices sit at different depths, so the two models predict different silhouettes; the capture must
    # contradict the rejected model, or the fixture would not tell them apart.
    if($other.Bad -lt 100){throw "Fixture does not discriminate the projection models: rejected-model mismatches=$($other.Bad)"}
    $label=if($Projection -eq 'runtime07'){'Observed baseline runtime0.7 w=depth+1 (projection defect); not ideal pinhole projection'}else{'Corrected pinhole projection w=depth'}
    [pscustomobject]@{Projection=$Projection; RendererSHA256=$receipt.renderer_sha256; VertexDepths=$depths; ProjectedVertices=$points; InteriorSamples=$selected.Inside; ExteriorSamples=$selected.Outside; MismatchSamples=$selected.Bad; RejectedModelMismatchSamples=$other.Bad; EdgeTolerancePixels=3; Scope=$label}
} finally { $bitmap.Dispose() }
