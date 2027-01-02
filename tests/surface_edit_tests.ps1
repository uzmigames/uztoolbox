param([Parameter(Mandatory = $true)][string]$Exe, [Parameter(Mandatory = $true)][string]$Fixture)
# geometry.clay on the two boxes of the probe fixture: 1 x 1 x 0.2 m, the second one 0.5 m above the first. geometry.compare on the same boxes and copies
# with one corner of the upper box 0.1 m higher (moved), and with its polygons in another order (other).
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$work = Join-Path ([IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))) ([Guid]::NewGuid().ToString('N'))
$count = 0
function Check($Condition, [string]$Message) { if (-not $Condition) { throw "Assertion failed: $Message" }; $script:count++ }
function Near($A, $B, $Room = 1e-9) { return [Math]::Abs($A - $B) -le $Room }
function Op([string[]]$Words) { $script:said = & $Exe op @Words 2>&1 | Out-String; return $LASTEXITCODE }
function Report([string]$Out) { return Get-Content -LiteralPath (Join-Path $work $Out 'report.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 32 }
function Text([string]$Name, [string]$Content) { $path = Join-Path $work $Name; [IO.File]::WriteAllText($path, $Content); return $path }
function Hash([string]$Name) { return (Get-FileHash -LiteralPath (Join-Path $work $Name)).Hash }
try {
    $null = New-Item -ItemType Directory -Path $work -Force
    & $Fixture --scene $work
    Check ($LASTEXITCODE -eq 0) 'the fixture writes its scenes'
    $boxes = Join-Path $work 'boxes.uzsource'
    $before = Hash 'boxes.uzsource'
    function Clay([string]$Out, [string]$Views, [string[]]$Words) { return Op (@('geometry.clay', '--source', "input=$boxes", '--source', "views=$Views", '--output-dir', (Join-Path $work $Out)) + $Words) }

    $views = Text 'views.json' '{"views": {"side": [0, 0, [0.5, 0.5, 0.45], 2], "above": [0, 90, [0.5, 0.5, 0.45], 2], "close": [30, 20, [0.5, 0.5, 0.8], 0.1]}}'
    Check ((Clay 'a' $views @('--size', '200', '--columns', '2', '--samples', '1')) -eq 0) "clay runs: $said"
    $rows = (Report 'a').summary.views
    Check (($rows.name -join ' ') -eq 'side above close') 'the views keep the order of the file'
    # 100 pixels a metre: from the side two bars of 100 x 20, from above one square of 100 x 100, close by nothing but the box.
    Check ($rows[0].covered_pixels -eq 4000 -and $rows[1].covered_pixels -eq 10000 -and $rows[2].covered_pixels -eq 40000) "the form covers what it should: $($rows.covered_pixels)"
    Check (Near $rows[0].mm_per_pixel 10) 'the scale of the picture'
    $png = [IO.File]::ReadAllBytes((Join-Path $work 'a/clay.png'))
    Check ($png[0] -eq 0x89 -and ($png[18] * 256 + $png[19]) -eq 400 -and ($png[22] * 256 + $png[23]) -eq 400) 'three views in two columns make a sheet of 2 by 2'

    Check ((Clay 'b' $views @('--size', '200', '--columns', '2', '--samples', '1')) -eq 0) 'clay runs again'
    Check ((Hash 'a/clay.png') -eq (Hash 'b/clay.png')) 'the same picture every time'
    Check ((Clay 'c' $views @('--size', '200', '--grid', '0.5', '--edges', '--backs', '--columns', '2', '--samples', '1')) -eq 0) "ruler, edges and backs: $said"
    Check ((Hash 'c/clay.png') -ne (Hash 'a/clay.png')) 'and they are seen'
    Check ((Clay 'd' (Text 'none.json' '{}') @('--size', '64')) -eq 0 -and ((Report 'd').summary.views.name -join ' ') -eq 'front left back right') 'without a view the four sides are drawn'

    Check ((Clay 'e' (Text 'away.json' '{"away": [0, 0, [50, 0, 0], 1]}') @('--size', '64')) -eq 2 -and -not (Report 'e').diagnostics_pass) 'a camera that sees nothing is a defect'
    Check ((Clay 'f' (Text 'bad.json' '{"flat": [0, 0, [0, 0, 0], 0]}') @()) -eq 1 -and $said -match 'flat') 'a view without a width is refused by its name'
    Check ((Clay 'f' $views @('--grid', '0.001')) -eq 1 -and $said -match 'four pixels') 'a ruler too fine to read is refused'
    Check (-not (Test-Path -LiteralPath (Join-Path $work 'f'))) 'a refused call writes nothing'
    Check ((Clay 'a' $views @()) -eq 1 -and $said -match 'already exists') 'an existing directory is refused'
    Check ((Hash 'boxes.uzsource') -eq $before) 'the document is only read'

    function Test-Edit([string]$Out, [string]$After, [string]$Region, [string[]]$Words) {
        return Op (@('geometry.compare', '--source', "before=$boxes", '--source', "after=$(Join-Path $work $After)", '--source', "region=$Region", '--source', "views=$views", '--output-dir', (Join-Path $work $Out), '--size', '100') + $Words)
    }
    $corner = Text 'corner.json' '{"schema": "uzasset.region/1", "places": [{"ellipsoid": [1, 1, 0.9], "radii": [0.1, 0.1, 0.1]}]}'
    $elsewhere = Text 'elsewhere.json' '{"schema": "uzasset.region/1", "places": [{"box": [[-0.1, -0.1, -0.1], [0.1, 0.1, 0.1]]}]}'
    Check ((Test-Edit 'g' 'moved.uzsource' $corner @()) -eq 0) "a corner that moved inside the region passes: $said"
    $row = (Report 'g').summary.meshes[0]
    Check ($row.inside.vertices -eq 1 -and $row.inside.moved -eq 1 -and (Near $row.inside.greatest_mm 100 1e-9) -and $row.outside.moved -eq 0) 'the way of the corner'
    Check ((Near $row.volume_m3[0] 0.4 1e-12) -and $row.volume_m3[1] -gt 0.4 -and $row.faces_turned_over -eq 0) 'the volume of the boxes'
    Check ((Test-Edit 'h' 'moved.uzsource' $elsewhere @()) -eq 2) 'the same corner outside the region fails'
    $row = (Report 'h').summary.meshes[0]
    Check ($row.outside.moved -eq 1 -and $row.outside.farthest.vertex -eq 14 -and $row.inside.moved -eq 0) 'and is named'
    Check ((Test-Edit 'i' 'moved.uzsource' $elsewhere @('--tolerance', '0.2')) -eq 0) 'the tolerance is an option'
    Check ((Test-Edit 'j' 'other.uzsource' $corner @()) -eq 2 -and -not (Report 'j').summary.meshes[0].same_polygons) 'other polygons fail'
    Check (Test-Path -LiteralPath (Join-Path $work 'j/compare.png')) 'and are shown all the same'
    Check ((Test-Edit 'k' 'moved.uzsource' (Text 'r1.json' '{"schema": "uzasset.region/1", "places": [{"ball": [0, 0, 0]}]}') @()) -eq 1 -and $said -match 'places\[0\]') 'an unknown place is refused by its number'
    Check ((Test-Edit 'k' 'moved.uzsource' (Text 'r2.json' '{"schema": "uzasset.region/1", "places": [{"attribute": "none"}]}') @()) -eq 1 -and $said -match 'no attribute none') 'an attribute that is not there is refused'

    # The net is a saddle z = x y, whose points are the mean of their neighbours, with one point pulled out by 5 mm on the seam of its two halves.
    $net = Join-Path $work 'net.uzsource'
    $ball = Text 'ball.json' '{"schema": "uzasset.region/1", "places": [{"line": [[0, 0, 0]], "radius": 0.035}]}'
    function Smooth([string]$Out, [string]$Region, [string[]]$Words) { return Op (@('geometry.smooth', '--source', "input=$net", '--source', "region=$Region", '--output-dir', (Join-Path $work $Out)) + $Words) }
    Check ((Smooth 'l' $ball @('--plate')) -eq 0) "a plate is laid: $said"
    $row = (Report 'l').summary.meshes[0]
    # 37 points of the grid lie within 35 mm of the middle; the 7 of them on the seam are there twice. The point on the seam goes back into the saddle, the others were in it.
    Check ($row.in_region -eq 44 -and (Near $row.way_mm.max 5 1e-6) -and (Near $row.way_mm.p50 0 1e-6)) "the plate is the saddle: $($row | ConvertTo-Json -Compress)"
    Check ((Smooth 'm' $ball @('--rounds', '2000')) -eq 0 -and (Near (Report 'm').summary.meshes[0].way_mm.max 5 1e-6)) 'many rounds of the mean lead there too'
    Check ((Smooth 'n' $ball @('--rounds', '1', '--factor', '0.5')) -eq 0 -and (Near (Report 'n').summary.meshes[0].way_mm.max 2.5 1e-9)) 'one round goes half of the way'
    Check ((Smooth 'o' $ball @('--plate', '--limit', '0.001')) -eq 0 -and (Near (Report 'o').summary.meshes[0].way_mm.max 1 1e-9)) 'no point goes past the limit'
    $edited = Join-Path $work 'l/edited.uzsource'
    Check ((Op @('geometry.compare', '--source', "before=$net", '--source', "after=$edited", '--source', "region=$ball", '--source', "views=$(Text 'top.json' '{"top": [0, 90, [0, 0, 0], 0.2]}')", '--size', '64', '--tolerance', '0', '--output-dir', (Join-Path $work 'p'))) -eq 0) "outside the region nothing moved, not by a bit: $said"
    Check ((Smooth 'q' (Text 'whole.json' '{"schema": "uzasset.region/1", "places": [{"whole": true}]}') @('--plate')) -eq 1 -and $said -match 'edge to run on from') 'a plate without an edge is refused'
    Check ((Smooth 'r' (Text 'far.json' '{"schema": "uzasset.region/1", "places": [{"line": [[9, 9, 9]], "radius": 0.1}]}') @()) -eq 2) 'a region without a point is a defect'

    # By a length. The point that was pulled out goes back, without a region too; and a document that gives the whole mesh says the same.
    Check ((Smooth 'la' $ball @('--length', '60', '--free-seams')) -eq 0) "dents shorter than 60 mm: $said"
    $row = (Report 'la').summary.meshes[0]
    Check ($row.way_mm.max -gt 4 -and $row.way_mm.max -lt 5.5 -and $row.held.seam_edges -eq 0 -and $row.crossings.new -eq 0) "the dent goes: $($row | ConvertTo-Json -Compress -Depth 8)"
    Check ((Op @('geometry.smooth', '--source', "input=$net", '--length', '60', '--free-seams', '--output-dir', (Join-Path $work 'lb'))) -eq 0 -and (Report 'lb').region -eq 'whole document') "without a region: $said"
    Check ((Smooth 'lc' (Text 'whole.json' '{"schema": "uzasset.region/1", "places": [{"whole": true}]}') @('--length', '60', '--free-seams')) -eq 0 -and (Hash 'lb/edited.uzsource') -eq (Hash 'lc/edited.uzsource')) 'which is the whole mesh, the same every time'
    Check ((Smooth 'ld' $ball @('--length', '60', '--plate')) -eq 1 -and $said -match 'two ways') 'a length and a plate together are refused'
    Check ((Op @('geometry.smooth', '--source', "input=$net", '--source', "other=$net", '--output-dir', (Join-Path $work 'le'))) -eq 1) 'a source that it does not know is refused'
    # Only the length may go without a region: the old ways would take the whole document.
    Check ((Op @('geometry.smooth', '--source', "input=$net", '--output-dir', (Join-Path $work 'lf'))) -eq 1 -and $said -match 'requires source region' -and -not (Test-Path -LiteralPath (Join-Path $work 'lf'))) "rounds without a region are refused: $said"
    Check ((Op @('geometry.smooth', '--source', "input=$net", '--plate', '--output-dir', (Join-Path $work 'lf'))) -eq 1 -and $said -match 'requires source region') "a plate without a region is refused: $said"
    # Nothing done is a defect with its reason: a length beyond the size of the mesh, and a region without a point.
    Check ((Smooth 'lg' $ball @('--length', '5000', '--free-seams')) -eq 2 -and (Report 'lg').reason -match 'shorter than the length') "a length larger than the mesh is a defect: $((Report 'lg').reason)"
    Check ((Smooth 'lh' (Join-Path $work 'far.json') @('--length', '60')) -eq 2 -and (Report 'lh').reason -match 'no point in the region') "a region without a point is one too: $((Report 'lh').reason)"
    Check (-not (Report 'la').Contains('reason')) 'what was smoothed needs no reason'

    # Weights, UV and attributes from the flat net of 20 x 20 cells to one of 10 x 10 on the same ground: weight and UV grow evenly with x and y, so they are known everywhere.
    $flat = Join-Path $work 'flat.uzsource'; $coarse = Join-Path $work 'coarse.uzsource'
    function Send-Layers([string]$Out, [string]$To, [string[]]$Words) { return Op (@('geometry.carry', '--source', "input=$(Join-Path $work $To)", '--source', "from=$flat", '--output-dir', (Join-Path $work $Out)) + $Words) }
    Check ((Send-Layers 'u' 'coarse.uzsource' @('--weights', '--uv', '--attributes')) -eq 0) "layers are carried: $said"
    $row = (Report 'u').summary.meshes[0]
    Check ($row.weights.places_without_weight -eq 0 -and $row.weights.most_influences -eq 2 -and (Near $row.weights.way_mm.max 0 1e-9) -and $row.uv.faces_turned_over -eq 0) 'on the ground nothing is far'
    & $Fixture --check-carried (Join-Path $work 'u/carried.uzsource')
    Check ($LASTEXITCODE -eq 0) 'weights, UV and attributes are those of the place'
    Check ((Send-Layers 'v' 'coarse.uzsource' @()) -eq 1 -and $said -match 'nothing to carry') 'nothing asked for is refused'
    $tube = Join-Path $work 'tube.uzsource'
    Check ((Op @('geometry.carry', '--source', "input=$tube", '--source', "from=$tube", '--uv', '--output-dir', (Join-Path $work 'x'))) -eq 0) "a tube onto itself: $said"
    Check ((Op @('geometry.compare', '--source', "before=$tube", '--source', "after=$(Join-Path $work 'x/carried.uzsource')", '--source', "region=$(Text 'all.json' '{"schema": "uzasset.region/1", "places": [{"whole": true}]}')", '--source', "views=$(Text 'four.json' '{}')", '--size', '64', '--output-dir', (Join-Path $work 'y'))) -eq 0) "an island that meets itself at a seam keeps its UV: $said"
    Check ((Send-Layers 'v' 'boxes.uzsource' @('--uv', '--max-distance', '0.01')) -eq 2 -and (Report 'v').summary.meshes[0].uv.too_far -gt 0) 'a place too far away is a defect'
    Check ((Send-Layers 'w' 'coarse.uzsource' @('--weights', '--same-part')) -eq 0) "by parts: $said"
    & $Fixture --check-carried (Join-Path $work 'w/carried.uzsource')
    Check ($LASTEXITCODE -eq 0) 'by parts the weights are the same here'
    "surface_edit_tests: $count checks passed"
} finally {
    if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
}
