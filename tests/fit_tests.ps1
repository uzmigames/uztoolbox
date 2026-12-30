param([Parameter(Mandatory = $true)][string]$Exe, [Parameter(Mandatory = $true)][string]$Fixture)
# fit.ties and fit.shape from the command line, on the tube with a sleeve, a plate and a strap that tests/fit_tests.cpp writes.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$work = Join-Path ([IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))) ([Guid]::NewGuid().ToString('N'))
$count = 0
function Check($Condition, [string]$Message) { if (-not $Condition) { throw "Assertion failed: $Message" }; $script:count++ }
function Op([string[]]$Words) { $script:said = & $Exe op @Words 2>&1 | Out-String; return $LASTEXITCODE }
function Report([string]$Out) { return Get-Content -LiteralPath (Join-Path $work $Out 'report.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 32 }
function Text([string]$Name, [string]$Content) { $path = Join-Path $work $Name; [IO.File]::WriteAllText($path, $Content); return $path }
function Hash([string]$Name) { return (Get-FileHash -LiteralPath (Join-Path $work $Name)).Hash }
# The JSON at the head of a source document.
function Document([string]$Name) {
    $bytes = [IO.File]::ReadAllBytes((Join-Path $work $Name))
    return [Text.Encoding]::UTF8.GetString($bytes, 16, [BitConverter]::ToUInt64($bytes, 8)) | ConvertFrom-Json -AsHashtable -Depth 32
}
function Ties([string]$Out, [string]$How, [string[]]$Words = @()) {
    return Op (@('fit.ties', '--source', "input=$work/gear.uzsource", '--source', "body=$work/body.uzsource", '--source', "how=$(Text "$Out.json" $How)", '--output-dir', (Join-Path $work $Out)) + $Words)
}
function Shape([string]$Out, [string]$How, [string]$From = 'ties', [string[]]$Words = @()) {
    return Op (@('fit.shape', '--source', "ties=$work/$From/ties.uzsource", '--source', "how=$(Text "$Out.json" $How)", '--output-dir', (Join-Path $work $Out)) + $Words)
}
try {
    $null = New-Item -ItemType Directory -Path $work -Force
    & $Fixture --scene $work
    Check ($LASTEXITCODE -eq 0) 'the fixture writes its scenes'

    $how = '{"mesh": "Gear", "body": "fit", "leave_out": ["head"]}'
    Check ((Ties 'ties' $how) -eq 0) "ties: $said"
    $r = Report 'ties'
    Check ($r.summary.stiff_groups -eq 1 -and $r.summary.points_by_group['0'] -eq 143 -and $r.summary.fitting_body.points -eq 2928) "what was tied: $($r.summary | ConvertTo-Json -Depth 4)"
    $made = Document 'ties/ties.uzsource'
    Check ($made.schema -eq 'uzasset.source/2' -and $made.meshes[0].properties.fit_ties -eq '40' -and $made.meshes[0].attributes.Count -eq 82) 'the ties are attributes of the piece'
    Check ((Ties 'again' $how @('--threads', '1')) -eq 0 -and (Hash 'again/ties.uzsource') -eq (Hash 'ties/ties.uzsource')) 'one thread or two'

    # Two bodies in one run, the second with its bones in another order and a layer under the piece.
    $bodies = '"bodies": [{"name": "same", "file": "body.uzsource"}, {"name": "wide", "file": "wide.uzsource", "under": {"file": "shirt.uzsource", "faces": "outer"}}]'
    Check ((Shape 'worn' "{$bodies}") -eq 0) "shapes: $said"
    $r = Report 'worn'
    Check ($r.bodies.Count -eq 2 -and $r.bodies[0].bend_mm -lt 1e-6 -and $r.bodies[1].bend_mm -lt 1e-6 -and $r.bodies[1].skin.points_inside -eq 0 -and $r.bodies[1].under.points_inside -eq 0) "clear and not bent: $($r.bodies | ConvertTo-Json -Depth 6)"
    Check ([Math]::Abs($r.bodies[0].groups[0].scale - 1) -lt 1e-6 -and $r.bodies[1].groups[0].scale -gt 1.05 -and $r.bodies[1].groups[0].bone -eq 'spine') "one scale and one bone for the plate: $($r.bodies | ForEach-Object groups | ConvertTo-Json -Compress -Depth 4)"
    $wide = Document 'worn/wide.uzsource'
    $all = Document 'worn/shapes.uzsource'
    Check (($wide.meshes[0].corners.count -eq $made.meshes[0].corners.count) -and $wide.meshes[0].positions.count -eq $made.meshes[0].positions.count) 'the same points and triangles'
    Check (($wide.bones | ForEach-Object name) -join ' ' -eq 'pelvis head spine') 'the bones of that body'
    Check ($all.schema -eq 'uzasset.source/3' -and (($all.meshes[0].morphs | ForEach-Object name) -join ' ') -eq 'same wide') 'every body is a morph'
    Check ((Shape 'one' "{$bodies}" 'ties' @('--threads', '1')) -eq 0 -and (Hash 'one/wide.uzsource') -eq (Hash 'worn/wide.uzsource') -and (Hash 'one/shapes.uzsource') -eq (Hash 'worn/shapes.uzsource')) 'one thread or two, the same files'
    Check ((Op @('export.fbx', '--source', "input=$work/worn/shapes.uzsource", '--output-dir', (Join-Path $work 'fbx'))) -eq 0) "the morphs go into an FBX: $said"
    Check ((Shape 'asked' '{"clear": 0.004, "bones": {"0": "pelvis"}, "influences": 4, "bodies": [{"name": "wide", "file": "wide.uzsource"}]}') -eq 0 -and (Report 'asked').bodies[0].groups[0].bone -eq 'pelvis') "a bone that was named: $said"

    # A layer that faces inward, just within the skin: no place is clear of both. It is written, and said.
    Check ((Shape 'caught' '{"bodies": [{"name": "wide", "file": "wide.uzsource", "under": {"file": "pinch.uzsource", "faces": "outer"}}]}') -eq 2) "a plate that cannot be clear: $said"
    $caught = (Report 'caught').bodies[0]
    Check (($caught.defects -join '; ') -match 'group 0 cannot be brought clear' -and (Test-Path -LiteralPath (Join-Path $work 'caught/wide.uzsource'))) "what is wrong is named: $($caught.defects -join '; ')"

    # What it was not tied to, and what it does not know.
    foreach ($bad in @(@('order', '{"bodies": [{"name": "other", "file": "other.uzsource"}]}', 'not the one'), @('none', '{"bodies": []}', 'list of bodies'), @('twice', '{"bodies": [{"name": "a", "file": "wide.uzsource"}, {"name": "a", "file": "wide.uzsource"}]}', 'twice'),
            @('away', '{"bodies": [{"name": "a", "file": "../wide.uzsource"}]}', "'\.\.'"), @('word', '{"cloth": 1, "bodies": []}', 'cloth'), @('bone', '{"bones": {"0": "tail"}, "bodies": [{"name": "a", "file": "wide.uzsource"}]}', 'no such bone'),
            @('part', '{"bones": {"3": "spine"}, "bodies": [{"name": "a", "file": "wide.uzsource"}]}', 'no stiff group'))) {
        Check ((Shape $bad[0] $bad[1]) -eq 1 -and $said -match $bad[2]) "$($bad[0]) is refused: $said"
    }
    foreach ($bad in @(@('carrier', '{"body": "belly"}', 'belly'), @('finger', '{"body": "fit", "leave_out": ["thumb"]}', 'thumb'), @('attribute', '{"body": "fit", "group": "parts"}', 'parts'))) {
        Check ((Ties $bad[0] $bad[1]) -eq 1 -and $said -match $bad[2]) "$($bad[0]) is refused: $said"
    }
    "fit_tests: $count checks passed"
} finally {
    if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
}
