param([Parameter(Mandatory = $true)][string]$Exe, [Parameter(Mandatory = $true)][string]$Fixture)
# geometry.thickness and geometry.distance on two boxes of known size: 1 x 1 x 0.2 m, the second one 0.5 m above the first
# in the same mesh; and one flat square 3 m above the ground of the first box. uv.audit on two squares with a UV, one of them mirrored.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$work = Join-Path ([IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))) ([Guid]::NewGuid().ToString('N'))
$count = 0
function Check($Condition, [string]$Message) { if (-not $Condition) { throw "Assertion failed: $Message" }; $script:count++ }
function Near($A, $B) { return [Math]::Abs($A - $B) -lt 1e-9 }
function Op([string[]]$Words) { $script:said = & $Exe op @Words 2>&1 | Out-String; return $LASTEXITCODE }
function Report([string]$Out) { return Get-Content -LiteralPath (Join-Path $work $Out 'report.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 32 }
try {
    $null = New-Item -ItemType Directory -Path $work -Force
    & $Fixture --scene $work
    Check ($LASTEXITCODE -eq 0) 'the fixture writes its scenes'
    $boxes = Join-Path $work 'boxes.uzsource'; $square = Join-Path $work 'square.uzsource'
    $before = (Get-FileHash -LiteralPath $boxes).Hash

    Check ((Op @('geometry.thickness', $boxes, '--output-dir', (Join-Path $work 'a'))) -eq 0) "thickness runs: $said"
    $row = (Report 'a').summary.meshes[0]
    Check ($row.faces -eq 12) 'polygons are counted, not triangles'
    # 4 faces look up or down through 0.2 m, 8 through 1 m; between the boxes lie 0.5 m, elsewhere nothing.
    Check ((Near $row.thickness_m.min (0.2 - 2e-5)) -and (Near $row.thickness_m.max (1 - 2e-5))) 'the thickness of the boxes'
    Check ((Near $row.opening_m.min (0.5 - 2e-5)) -and (Near $row.opening_m.max 9)) 'the way to the next surface, 9 where there is none'
    Check ($row.faces_without_thickness -eq 0 -and $row.faces_without_opening -eq 10) 'the faces that meet nothing'

    # The document that was written is read again: its attributes stay, and the measures replace themselves.
    $again = Join-Path $work 'a/measured.uzsource'
    Check ((Op @('geometry.thickness', $again, '--miss', '0.4', '--output-dir', (Join-Path $work 'b'))) -eq 0) "a measured document is measured again: $said"
    Check ((Near (Report 'b').summary.meshes[0].opening_m.max 0.4)) 'the reach is an option'
    Check ((Get-Item (Join-Path $work 'b/measured.uzsource')).Length -eq (Get-Item $again).Length) 'the attributes are replaced, not added'

    Check ((Op @('geometry.distance', '--source', "input=$square", '--source', "against=$boxes", '--output-dir', (Join-Path $work 'c'))) -eq 0) "distance runs: $said"
    $d = (Report 'c').summary.meshes[0]
    # The square is 3 m up over the boxes, whose top is at 0.9 m; one of its corners lies 1 m outside them.
    Check ($d.vertices -eq 4 -and (Near $d.distance_m.min 2.1) -and (Near $d.distance_m.max ([Math]::Sqrt(2.1 * 2.1 + 1)))) 'the distances of the square'

    Check ((Op @('geometry.thickness', $boxes, '--output-dir', (Join-Path $work 'a'))) -ne 0 -and $said -match 'already exists') 'an existing directory is refused'
    Check ((Op @('geometry.thickness', $boxes, '--miss', '0', '--output-dir', (Join-Path $work 'd'))) -ne 0) 'a reach of nothing is refused'
    Check (-not (Test-Path -LiteralPath (Join-Path $work 'd'))) 'a refused call writes nothing'
    Check ((Get-FileHash -LiteralPath $boxes).Hash -eq $before) 'the document is only read'

    function Audit([string]$Name, [string[]]$Words) {
        $code = Op (@('uv.audit') + $Words + @('--output', (Join-Path $work $Name)))
        if ($code -eq 1) { return @{ code = 1 } }
        $report = Get-Content -LiteralPath (Join-Path $work $Name) -Raw | ConvertFrom-Json -AsHashtable -Depth 32
        return @{ code = $code; pass = $report.diagnostics_pass; v = $report.summary.meshes[0].uv_validation }
    }
    $sheets = Join-Path $work 'sheets.uzsource'
    $a = Audit 'whole.json' @($sheets, '--resolution', '1024')
    Check ($a.code -eq 2 -and -not $a.pass -and $a.v.uv_flipped_triangles -eq 2) "the mirrored square fails the gate with exit code 2: $said"
    Check ($a.v.object -eq 'Sheets_Low' -and $a.v.triangles -eq 4 -and $a.v.uv_islands -eq 2 -and (Near $a.v.island_gap_min_px 256)) 'both squares are judged'
    Check ($null -eq $a.v.material -and $null -eq $a.v.density_floor_px_cm -and $null -eq $a.v.surface_fraction_density_below_floor) 'no material and no floor were asked for'
    $a = Audit 'skin.json' @($sheets, '--resolution', '1024', '--material', '0', '--density-floor', '30')
    Check ($a.code -eq 0 -and $a.v.numerical_gate_pass -and $a.v.material -eq 'Skin' -and $a.v.triangles -eq 2) "the good square alone passes: $said"
    Check ((Near $a.v.surface_fraction_density_below_floor 1) -and [Math]::Abs($a.v.texel_density_global_px_cm - 25.6) -lt 1e-4) 'the density is measured, not judged'
    Check ((Audit 'horn.json' @($sheets, '--resolution', '1024', '--material', '1')).v.uv_flipped_triangles -eq 2) 'the slots of the mesh lead to the material'
    Check ((Audit 'none.json' @($sheets, '--material', '2')).code -eq 1 -and $said -match 'Unused') 'a material without a face is refused'
    Check ((Audit 'far.json' @($sheets, '--material', '3')).code -eq 1) 'a material the document does not have is refused'
    Check ((Audit 'quads.json' @($boxes)).code -eq 1 -and $said -match 'no triangles') 'polygons are refused'
    "surface_probe_tests: $count checks passed"
} finally {
    if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
}
