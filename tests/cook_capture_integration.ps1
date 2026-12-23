param(
    [Parameter(Mandatory=$true)][string]$Exe,
    [Parameter(Mandatory=$true)][string]$Renderer,
    [Parameter(Mandatory=$true)][string]$Source,
    [ValidateSet('runtime07','pinhole')][string]$Projection='runtime07',
    [string]$WorkRoot = ''
)
$ErrorActionPreference = 'Stop'
foreach ($path in @($Exe,$Renderer,$Source)) {
    if (-not [IO.Path]::IsPathFullyQualified($path)) { throw 'Inputs must be absolute paths' }
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing input: $path" }
}
$root = if ($WorkRoot) { [IO.Path]::GetFullPath($WorkRoot) } else { [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work')) }
$work = Join-Path $root ('cook-capture-' + [guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($work) | Out-Null
$clock = [Diagnostics.Stopwatch]::StartNew()
function Run-Bounded([string]$Name,[string[]]$Arguments) {
    $remaining=240000-$clock.ElapsedMilliseconds
    if ($remaining -le 0) { throw 'Cook capture deadline exceeded' }
    $info=[Diagnostics.ProcessStartInfo]::new($Exe)
    $info.WorkingDirectory=$work
    $info.UseShellExecute=$false
    $info.CreateNoWindow=$true
    $info.RedirectStandardOutput=$true
    $info.RedirectStandardError=$true
    foreach ($argument in $Arguments) { $info.ArgumentList.Add($argument) }
    $process=[Diagnostics.Process]::new()
    $process.StartInfo=$info
    $started=$false
    $elapsed=[Diagnostics.Stopwatch]::StartNew()
    try {
        if (-not $process.Start()) { throw "Cannot start $Name" }
        $started=$true
        $stdout=$process.StandardOutput.ReadToEndAsync()
        $stderr=$process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit([int]$remaining)) { throw "$Name deadline exceeded" }
        $stdout.GetAwaiter().GetResult() | Set-Content -LiteralPath (Join-Path $work "$Name.stdout.log")
        $stderr.GetAwaiter().GetResult() | Set-Content -LiteralPath (Join-Path $work "$Name.stderr.log")
        @{NaturalExit=$true; ExitCode=$process.ExitCode; PID=$process.Id; ElapsedSeconds=$elapsed.Elapsed.TotalSeconds} | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $work "$Name.process.json")
        if ($process.ExitCode -ne 0) { throw "$Name failed with exit $($process.ExitCode); evidence $work" }
    } finally {
        if ($started -and -not $process.HasExited) { $process.Kill($true); [void]$process.WaitForExit(5000) }
        $process.Dispose()
    }
}
$sourceHash=(Get-FileHash -LiteralPath $Source -Algorithm SHA256).Hash
$cooked=Join-Path $work 'cooked'
Run-Bounded 'cook' @('cook-preview',$Source,'--output',$cooked)
$scene=Join-Path $cooked 'scene.uzscene'
$capture=Join-Path $work 'capture.png'
Run-Bounded 'capture' @('preview',$scene,'--renderer',$Renderer,'--capture',$capture,'--frames','120')
$receipt=Get-Content -LiteralPath ($capture+'.json') -Raw | ConvertFrom-Json
if ($receipt.mesh_components -ne 2 -or $receipt.runtime_synced_mesh_counter -ne 2) { throw 'Expected both cooked primitive meshes in runtime' }
$expected=@($receipt.mesh_readiness.expected_assets)
$confirmed=@($receipt.mesh_readiness.confirmed_assets)
if ($expected.Count -ne 2 -or $confirmed.Count -ne 2 -or (Compare-Object $expected $confirmed)) { throw 'Both cooked mesh resources must have loader confirmation' }
if (Compare-Object @('mesh-0000.uzmesh','mesh-0001.uzmesh') $confirmed) { throw 'Unexpected cooked mesh resource paths' }
if ((Get-FileHash -LiteralPath $Source -Algorithm SHA256).Hash -ne $sourceHash) { throw 'GLB source mutated' }
$pixels=& (Join-Path $PSScriptRoot 'test_preview_capture.ps1') -Image $capture -AsymmetricTetrahedron -Projection $Projection
# Re-cook the second camera distance so its scene and manifest retain valid provenance.
$near=Join-Path $work 'cooked-near'
Run-Bounded 'cook-near' @('cook-preview',$Source,'--output',$near,'--distance-factor','0.7')
$nearCapture=Join-Path $work 'capture-near.png'
Run-Bounded 'capture-near' @('preview',(Join-Path $near 'scene.uzscene'),'--renderer',$Renderer,'--capture',$nearCapture,'--frames','120')
$nearReceipt=Get-Content -LiteralPath ($nearCapture+'.json') -Raw | ConvertFrom-Json
if ($nearReceipt.mesh_components -ne 2 -or $nearReceipt.renderer_sha256 -ne $receipt.renderer_sha256) { throw 'Near capture must use the same meshes and renderer' }
$nearPixels=& (Join-Path $PSScriptRoot 'test_preview_capture.ps1') -Image $nearCapture -AsymmetricTetrahedron -Projection $Projection
if ((Get-FileHash -LiteralPath $Source -Algorithm SHA256).Hash -ne $sourceHash) { throw 'GLB source mutated after near capture' }
$result=[pscustomobject]@{Evidence=$work; ElapsedSeconds=$clock.Elapsed.TotalSeconds; SourceSHA256=$sourceHash.ToLowerInvariant(); SourceUnchanged=$true; MeshComponents=$receipt.mesh_components; SyncedMeshes=$receipt.runtime_synced_mesh_counter; Pixels=$pixels; NearPixels=$nearPixels; Scope='Synthetic cooked GLB geometry only; visual review required; not PBR acceptance.'}
$result | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath (Join-Path $work 'report.json')
$result
