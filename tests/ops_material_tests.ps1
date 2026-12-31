param([Parameter(Mandatory = $true)][string]$Exe, [Parameter(Mandatory = $true)][string]$Fixture)
# material.merge through the program: the 'op' command for two pieces with a far sheet and a variant, the hashes and the
# relative paths of the plan, the same bytes twice, a fringe that is left out or dropped, what it refuses, and the same FBX
# from the job service. The content of the meshes is the matter of material_merge_tests.

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$Fixture = (Resolve-Path -LiteralPath $Fixture).Path
$workRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))
$work = Join-Path $workRoot ([Guid]::NewGuid().ToString('N'))
$root = Join-Path $work 'assets'
$token = [Guid]::NewGuid().ToString('N') + [Guid]::NewGuid().ToString('N')
$count = 0
$server = $null

function Check($Condition, [string]$Message) {
    if (-not $Condition) { throw "Assertion failed: $Message" }
    $script:count++
}
function Hash([string]$Path) { return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }
function Request {
    return [ordered]@{
        schema = 'uzasset.material-merge/1'; name = 'Outfit'
        sheet = [ordered]@{ size = 512; far_size = 256; far_from_level = 2; gutter_texels = 16 }
        materials = [ordered]@{
            Skin = @{ maps = @{ BaseColor = 'skin.png' } }
            Leather = @{ maps = @{ BaseColor = 'leather.png'; ORM = 'leather.png' } }
            Fringe = @{ maps = @{ BaseColor = 'holes.png' } }
        }
        pieces = @(
            [ordered]@{ id = 'Body'; levels = @('body0.fbx', 'body1.fbx', 'body2.fbx') },
            [ordered]@{ id = 'Gear'; levels = @('gear0.fbx', 'gear1.uzsource'); weight = 2; slots = @{ Leather = @{ region = 'Straps' } } })
        variants = @(@{ name = 'Raven'; maps = @{ Skin = @{ BaseColor = 'raven.png' } } })
    }
}
function Manifest([string]$Name, $Document) {
    $Document | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $root "$Name.json") -Encoding utf8
}
function Merge([string]$Name, [string]$Out) {
    $script:said = & $Exe op material.merge --source "manifest=$(Join-Path $root "$Name.json")" --output-dir (Join-Path $work $Out) --threads 2 2>&1 | Out-String
    return $LASTEXITCODE
}
function Json([string]$Out, [string]$File) { return Get-Content -LiteralPath (Join-Path $work $Out $File) -Raw | ConvertFrom-Json -AsHashtable -Depth 32 }

try {
    $null = New-Item -ItemType Directory -Path $root -Force
    & $Fixture --fixture $root
    Check ($LASTEXITCODE -eq 0) 'the fixture writes its files'

    Manifest 'outfit' (Request)
    Check ((Merge 'outfit' 'a') -eq 0) "two pieces are merged: $said"
    $a = Json 'a' 'report.json'
    $files = @('Outfit_Plan_LOD0.fbx', 'Outfit.fbx', 'Outfit_Plan_LOD1.fbx', 'Outfit_LOD1.fbx', 'Outfit_Plan_LOD2.fbx', 'Outfit_LOD2.fbx', 'Outfit.merge-plan.json')
    Check ($a.diagnostics_pass -and (@($a.files) -join ',') -eq ($files -join ',')) "a mesh for the game and one for the plan at each level: $(@($a.files) -join ',')"
    Check (@($a.verification.files).Count -eq 6 -and @($a.verification.files | Where-Object { -not $_.ok }).Count -eq 0) 'every FBX was read back'
    foreach ($made in $a.verification.files) { Check ($made.sha256 -eq (Hash (Join-Path $work 'a' $made.file))) "the report names the bytes of $($made.file)" }
    Check (@($a.source_files).Count -eq 1 -and $a.source_files[0].sha256 -eq (Hash (Join-Path $root 'outfit.json'))) 'the report names the manifest'
    Check (@($a.tree_files).Count -eq 8) "and every file it was made from: $(@($a.tree_files).Count)"
    Check ($a.bones -eq 3 -and @($a.warnings) -match "'Gear' has 2 of 3 levels") 'one skeleton, and the missing level is told'
    Check ((@($a.levels.triangles) -join ',') -eq '118,22,10' -and (@($a.levels.material_slots) -join ',') -eq '2,2,2') "the triangles of the levels: $(@($a.levels.triangles) -join ',')"
    Check (@($a.left_out).Count -eq 1 -and $a.left_out[0].material -eq 'Fringe' -and $a.left_out[0].reason -match 'alpha in its BaseColor' -and $a.left_out[0].in_delivery) 'the fringe with holes is left out, and delivered'
    Check ((@($a.parts.piece) -join ',') -eq 'Body,Gear' -and (@($a.parts.weight) -join ',') -eq '1,2') 'a line for each part'
    foreach ($part in $a.parts) { Check ([Math]::Abs($part.texels_per_cm_far - $part.texels_per_cm_after / 2) -le 0.001) 'the far sheet has half the texels per cm' }

    $plan = Json 'a' 'Outfit.merge-plan.json'
    Check ($plan.schema -eq 'uz/merge-plan/1' -and $plan.sheet.size -eq 512 -and $plan.sheet.far_size -eq 256 -and $plan.sheet.far_from_level -eq 2 -and $plan.sheet.gutter_texels -eq 16) 'the sheet of the plan'
    Check ((@($plan.sources.Keys | Sort-Object) -join ',') -eq 'Leather,Skin' -and $plan.sources.Leather.orm.g -eq 'roughness') 'the merged materials, with the usual order of an ORM'
    Check ((@($plan.sources.Skin.size) -join 'x') -eq '512x512' -and (@($plan.sources.Leather.size) -join 'x') -eq '256x256') 'the largest map gives the size'
    $named = @($plan.sources.Skin.maps.BaseColor, $plan.sources.Leather.maps.BaseColor, $plan.sources.Leather.maps.ORM, $plan.variants[0].maps.Skin.BaseColor)
    Check ((@($named.file) -join ',') -eq '../assets/skin.png,../assets/leather.png,../assets/leather.png,../assets/raven.png') "the paths lead from the plan to the maps: $(@($named.file) -join ',')"
    foreach ($map in $named) { Check ($map.sha256 -eq (Hash (Join-Path $work 'a' $map.file))) "the plan names the bytes of $($map.file)" }
    Check (@($plan.levels).Count -eq 3) 'every level is in the plan'
    foreach ($level in $plan.levels) {
        Check ($level.sha256 -eq (Hash (Join-Path $work 'a' $level.mesh))) "the plan names the bytes of $($level.mesh)"
        Check ((@($level.ranges.piece) -join ',') -eq 'Body,Gear' -and $level.ranges[1].region -eq 'Straps' -and $level.ranges[1].first -eq $level.ranges[0]['count']) 'one range for each piece'
    }
    Check ((@($plan.levels[0].ranges | ForEach-Object { $_['count'] }) -join ',') -eq '64,36' -and @($plan.left_out)[0].material -eq 'Fringe') 'the ranges of the finest level and what stays outside'

    # The same request gives the same bytes; the seconds are only in the report.
    Check ((Merge 'outfit' 'b') -eq 0) "a second run: $said"
    foreach ($file in $files) { Check ((Hash (Join-Path $work 'b' $file)) -eq (Hash (Join-Path $work 'a' $file))) "the same $file twice" }

    $drop = Request
    $drop.materials.Fringe.drop = $true
    $drop.hue_strips = 'leather.png'
    $drop.dye_areas = @(@{ piece = 'Body'; id = 'coat'; source = 'Skin'; mask = 'skin.png'; channel = 'r'; middle = 0.02 })
    $drop.variants = @(@{ name = 'Raven'; hues = @(@{ id = 'Body'; hues = @(214, 0, 0, 0) }) })
    Manifest 'drop' $drop
    Check ((Merge 'drop' 'c') -eq 0) "the fringe is dropped: $said"
    $c = Json 'c' 'report.json'
    Check ((@($c.levels.triangles) -join ',') -eq '100,20,8' -and (@($c.levels.material_slots) -join ',') -eq '1,1,1' -and -not $c.left_out[0].in_delivery) "a dropped material is in no file: $(@($c.levels.triangles) -join ',')"
    $dyed = Json 'c' 'Outfit.merge-plan.json'
    Check ($dyed.hue_strips.sha256 -eq (Hash (Join-Path $root 'leather.png')) -and $dyed.dye_areas[0].middle -eq 0.02) 'the table of the hues and the middle of an area reach the plan'
    Check ($dyed.variants[0].hues[0].id -eq 'Body' -and (@($dyed.variants[0].hues[0].hues) -join ',') -eq '214,0,0,0') 'the hues of a variant reach the plan as they were given'

    function Refused([string]$Name, $Document, [string]$Reason) {
        Manifest $Name $Document
        Check ((Merge $Name 'no') -ne 0 -and $said -match $Reason) "'$Name' is refused: $said"
        Check (-not (Test-Path -LiteralPath (Join-Path $work 'no'))) "'$Name' writes nothing"
    }
    $bad = Request; $bad.pieces[0].levels = @('model.glb')
    Refused 'glb' $bad 'is a GLB'
    $bad = Request; $bad.pieces[0].bones = @()
    Refused 'key' $bad "unknown key 'bones'"
    $bad = Request; $bad.sheet.size = 8192
    Refused 'large' $bad 'needs its reason'
    $bad = Request; $bad.sheet.far_from_level = 3
    Refused 'far' $bad 'nothing would show the far set'
    Check ((Merge 'outfit' 'a') -ne 0 -and $said -match 'already exists') 'an existing directory is refused'

    # The job service copies the files the manifest names.
    $leaves = Request; $leaves.pieces[0].levels = @('../body0.fbx')
    Manifest 'leaves' $leaves
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0); $listener.Start()
    $port = $listener.LocalEndpoint.Port; $listener.Stop()
    $info = [Diagnostics.ProcessStartInfo]::new($Exe)
    $info.UseShellExecute = $false; $info.CreateNoWindow = $true
    foreach ($arg in @('serve', '--root', $root, '--store', (Join-Path $work 'store'), '--port', "$port")) { $info.ArgumentList.Add($arg) }
    $info.Environment['UZASSET_TOKEN'] = $token
    $server = [Diagnostics.Process]::Start($info)
    $call = @{ Headers = @{ Authorization = "Bearer $token" }; SkipHttpErrorCheck = $true; DisableKeepAlive = $true }
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($true) {
        try { $null = Invoke-RestMethod "http://127.0.0.1:$port/health" @call; break }
        catch { if ($timer.Elapsed.TotalSeconds -gt 10) { throw 'The service does not answer' }; Start-Sleep -Milliseconds 50 }
    }
    function Job([string]$Name) {
        $body = @{ schema_version = 1; operation = 'material.merge'; operation_version = 1; idempotency_key = $Name
            sources = @{ manifest = @{ input = "$Name.json"; source_sha256 = (Hash (Join-Path $root "$Name.json")) } } }
        $job = Invoke-RestMethod "http://127.0.0.1:$port/v1/jobs" -Method Post -ContentType 'application/json' -Body ($body | ConvertTo-Json -Depth 6) @call
        $timer = [Diagnostics.Stopwatch]::StartNew()
        while ($job.PSObject.Properties['id'] -and $job.state -notin @('succeeded', 'failed', 'cancelled')) {
            if ($timer.Elapsed.TotalSeconds -gt 60) { throw "Job $Name does not end" }
            Start-Sleep -Milliseconds 50
            $job = Invoke-RestMethod "http://127.0.0.1:$port/v1/jobs/$($job.id)" @call
        }
        if (-not $job.PSObject.Properties['state']) { return [pscustomobject]@{ state = 'refused'; answer = $job } }
        return $job
    }
    $entry = @((Invoke-RestMethod "http://127.0.0.1:$port/v1/operations" @call).operations | Where-Object { $_.name -eq 'material.merge' })[0]
    Check ($null -ne $entry -and $entry.writes_outputs -and @($entry.capabilities) -contains 'requires_tree_snapshot') 'the registry of the service lists the operation'
    $done = Job 'outfit'
    Check ($done.state -eq 'succeeded') "the job succeeds: $($done | ConvertTo-Json -Depth 6 -Compress)"
    foreach ($file in ($files -like '*.fbx')) {
        $made = @($done.outputs | Where-Object { $_.name -eq $file })[0]
        Check ($null -ne $made -and $made.sha256 -eq (Hash (Join-Path $work 'a' $file))) "the job makes the same $file"
    }
    $left = Job 'leaves'
    Check ($left.state -ne 'succeeded') 'a job that leaves its root is refused'
    Write-Output "Material operation checks passed: $count"
} finally {
    if ($server) {
        if (-not $server.HasExited) { $server.Kill($true); $null = $server.WaitForExit(5000) }
        $server.Dispose()
    }
    if ([IO.Path]::GetFileName($work) -notmatch '^[0-9a-f]{32}$') { throw 'Unsafe cleanup path' }
    if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
}
