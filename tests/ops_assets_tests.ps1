param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [Parameter(Mandatory = $true)][string]$Fixture,
    [Parameter(Mandatory = $true)][string]$ReferencesFixture)
# Asset operation family (src/ops_assets.cpp) through the generic CLI `op` and the job service:
# references.readiness on a synthetic reference package, assembly.measure, assembly.apply and assembly.evidence on
# box parts.

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$workRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))
$work = Join-Path $workRoot ([Guid]::NewGuid().ToString('N'))
$ctx = @{ Count = 0; Token = [Guid]::NewGuid().ToString('N') + [Guid]::NewGuid().ToString('N'); Port = 0
    Processes = [Collections.Generic.List[object]]::new(); Client = [Net.Http.HttpClient]::new() }
$ctx.Client.Timeout = [TimeSpan]::FromSeconds(10)
$ctx.Client.DefaultRequestHeaders.ConnectionClose = $true   # a new connection per request: the server closes an idle one after 2 s, which can drop a POST sent at that moment

function Check($Condition, [string]$Message) {
    if (-not $Condition) { throw "Assertion failed: $Message" }
    $ctx.Count++
}

function Start-Owned([string]$File, [string[]]$Arguments, [hashtable]$Environment = @{}) {
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $File
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    foreach ($arg in $Arguments) { $info.ArgumentList.Add($arg) }
    $null = $info.Environment.Remove('UZASSET_TOKEN')
    foreach ($key in $Environment.Keys) { $info.Environment[$key] = $Environment[$key] }
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = $info
    if (-not $process.Start()) { throw 'Process did not start' }
    $record = @{ Process = $process; Out = $process.StandardOutput.ReadToEndAsync(); Err = $process.StandardError.ReadToEndAsync() }
    $ctx.Processes.Add($record)
    return $record
}

# Runs a program to completion; returns its exit code and standard error.
function Invoke-Owned([string]$File, [string[]]$Arguments) {
    $record = Start-Owned $File $Arguments
    Check ($record.Process.WaitForExit(60000)) "$([IO.Path]::GetFileName($File)) $(@($Arguments | Select-Object -First 2) -join ' ') finishes"
    return @{ Code = $record.Process.ExitCode; Err = $record.Err.GetAwaiter().GetResult(); Out = $record.Out.GetAwaiter().GetResult() }
}

function Op([string[]]$Arguments) { return Invoke-Owned $Exe (@('op') + $Arguments) }
function Read-Json([string]$Path) { return Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json -AsHashtable -Depth 64 }
function Hash([string]$Path) { return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }
function Near($A, $B) { return [Math]::Abs([double]$A - [double]$B) -le 1e-6 }
function Near-Vec($A, $B) { for ($i = 0; $i -lt 3; $i++) { if (-not (Near $A[$i] $B[$i])) { return $false } }; return $true }

function Readiness([string]$Manifest, [string]$Recipe, [string]$Name) {
    $out = Join-Path $work "report-$Name.json"
    $run = Op @('references.readiness', '--source', "manifest=$Manifest", '--source', "recipe=$Recipe", '--output', $out)
    if ($run.Code -eq 1) { return @{ Code = 1; Err = $run.Err } }
    return @{ Code = $run.Code; Report = (Read-Json $out) }
}

function Has-Issue($Report, [string]$Kind, [string]$Item) {
    return @($Report.issues | Where-Object { $_.kind -eq $Kind -and $_.item -eq $Item }).Count -ge 1
}

function Request([string]$Method, [string]$Path, $Body = $null) {
    $message = [Net.Http.HttpRequestMessage]::new([Net.Http.HttpMethod]::new($Method), "http://127.0.0.1:$($ctx.Port)$Path")
    try {
        $message.Headers.Authorization = [Net.Http.Headers.AuthenticationHeaderValue]::new('Bearer', $ctx.Token)
        if ($null -ne $Body) {
            $text = $Body | ConvertTo-Json -Depth 20 -Compress
            $message.Content = [Net.Http.StringContent]::new($text, [Text.Encoding]::UTF8, 'application/json')
        }
        $response = $ctx.Client.SendAsync($message).GetAwaiter().GetResult()
        try {
            $text = $response.Content.ReadAsStringAsync().GetAwaiter().GetResult()
            return @{ Status = [int]$response.StatusCode; Json = ($text | ConvertFrom-Json -AsHashtable -Depth 64) }
        } finally { $response.Dispose() }
    } finally { $message.Dispose() }
}

function Wait-Job([string]$Id) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt 60) {
        $result = Request GET "/v1/jobs/$Id"
        if ($result.Json.state -in @('succeeded', 'failed', 'cancelled')) { return $result.Json }
        Start-Sleep -Milliseconds 20
    }
    throw "Job $Id did not reach a terminal state"
}

# Reports compared without absolute paths: the CLI reads the live tree, the job its snapshot.
function Clear-Paths($Node) {
    if ($Node -is [Collections.IDictionary]) {
        foreach ($key in @($Node.Keys)) {
            if ($key -in @('path', 'resolved_path', 'creature_root')) { $Node[$key] = '' } else { Clear-Paths $Node[$key] }
        }
    } elseif ($Node -is [Collections.IList]) { foreach ($item in $Node) { Clear-Paths $item } }
}
function Comparable($Report) {
    $copy = $Report | ConvertTo-Json -Depth 64 | ConvertFrom-Json -AsHashtable -Depth 64
    Clear-Paths $copy
    return ($copy | ConvertTo-Json -Depth 64 -Compress)
}

function Readiness-Body([string]$Dir, [string]$Key) {
    return @{ schema_version = 1; operation = 'references.readiness'; operation_version = 1; idempotency_key = $Key
        timeout_ms = 60000; options = @{}
        sources = @{ manifest = @{ input = "$Dir/Concept/reference-package.json"; source_sha256 = (Hash (Join-Path $root "$Dir/Concept/reference-package.json")) }
            recipe = @{ input = 'humanoid.json'; source_sha256 = (Hash (Join-Path $root 'humanoid.json')) } } }
}
function Assembly-Body([string]$Operation, [string]$Document, [string]$Key) {
    return @{ schema_version = 1; operation = $Operation; operation_version = 1; idempotency_key = $Key; timeout_ms = 60000
        options = @{}; sources = @{ assembly = @{ input = $Document; source_sha256 = (Hash (Join-Path $root $Document)) } } }
}

try {
    [IO.Directory]::CreateDirectory($work) | Out-Null

    # ---- references.readiness ----
    $creature = Join-Path $work 'Creature'
    $written = Invoke-Owned $ReferencesFixture @('--write-fixture', $creature)
    Check ($written.Code -eq 0) 'reference fixture written ready'
    $manifest = Join-Path $creature 'Concept/reference-package.json'
    $humanoid = Join-Path $work 'humanoid.json'
    Set-Content -LiteralPath $humanoid -Value '{"archetype": "humanoid"}' -NoNewline
    $quadruped = Join-Path $work 'quadruped.json'
    Set-Content -LiteralPath $quadruped -Value '{"reference_details": ["skull", "lower_legs"]}' -NoNewline
    $before = @{}
    Get-ChildItem -LiteralPath $creature -Recurse -File | ForEach-Object { $before[$_.FullName] = Hash $_.FullName }

    $ready = Readiness $manifest $humanoid 'ready'
    Check ($ready.Code -eq 0 -and $ready.Report.ready -and $ready.Report.diagnostics_pass) 'complete package is ready (exit 0)'
    Check ($ready.Report.operation -eq 'references.readiness' -and $ready.Report.source_files[0].sha256 -eq (Hash $manifest)) 'report names the manifest hash'
    Check ($ready.Report.recipe_source_files[0].sha256 -eq (Hash $humanoid)) 'report names the recipe hash'
    Check ((@($ready.Report.required_details) -join ',') -eq 'face,hand_front,hand_back') 'humanoid default details without reference_details'
    Check ($ready.Report.issues.Count -eq 0 -and $ready.Report.hashes.Count -ge 10) 'ready report lists no issues and every hashed file'

    $quad = Readiness $manifest $quadruped 'quadruped'
    Check ($quad.Code -eq 2 -and -not $quad.Report.ready) 'recipe reference_details change the required views'
    Check ((Has-Issue $quad.Report 'missing_view' 'details:skull') -and (Has-Issue $quad.Report 'missing_view' 'details:lower_legs')) 'every missing recipe detail is named'

    $package = Read-Json $manifest
    $package.anatomy.Remove('back')
    Set-Content -LiteralPath $manifest -Value ($package | ConvertTo-Json -Depth 20) -NoNewline
    $missing = Readiness $manifest $humanoid 'missing-view'
    Check ($missing.Code -eq 2 -and (Has-Issue $missing.Report 'missing_view' 'anatomy:back')) 'removed anatomy back view is named'

    $package.anatomy['back'] = 'Concept/../../outside.png'
    Set-Content -LiteralPath $manifest -Value ($package | ConvertTo-Json -Depth 20) -NoNewline
    [IO.File]::WriteAllBytes((Join-Path $work 'outside.png'), [byte[]](1, 2, 3))
    $traversal = Readiness $manifest $humanoid 'traversal'
    Check ($traversal.Code -eq 2 -and (Has-Issue $traversal.Report 'unsafe_path' 'anatomy:back')) 'traversal path in the package rejected'

    $loose = Join-Path $work 'reference-package.json'
    Copy-Item -LiteralPath $manifest -Destination $loose
    $layout = Readiness $loose $humanoid 'layout'
    Check ($layout.Code -eq 1 -and $layout.Err -match 'Concept/reference-package.json' -and $layout.Err -match 'requires_tree_snapshot') 'manifest outside <root>/Concept refused naming the tree requirement'
    foreach ($file in $before.Keys) {
        if ($file -ne $manifest) { Check ((Hash $file) -eq $before[$file]) "readiness leaves $([IO.Path]::GetFileName($file)) unchanged" }
    }

    # ---- assembly.measure / assembly.apply ----
    $fixtureDir = Join-Path $work 'assembly'
    Check ((Invoke-Owned $Fixture @($fixtureDir)).Code -eq 0) 'assembly fixture written'
    $set = Join-Path $fixtureDir 'set'
    $parts = @('body.glb', 'hand.glb', 'staff.glb') | ForEach-Object { Join-Path $set $_ }
    $partHashes = @{}
    foreach ($part in $parts) { $partHashes[$part] = Hash $part }

    $measurePath = Join-Path $work 'measure.json'
    $measure = Op @('assembly.measure', '--source', "assembly=$(Join-Path $set 'assembly.json')", '--output', $measurePath)
    Check ($measure.Code -eq 0) 'measure passes on the correct assembly (exit 0)'
    $m = Read-Json $measurePath
    Check ($m.source_files[0].sha256 -eq (Hash (Join-Path $set 'assembly.json'))) 'measure names the assembly document hash'
    $hand = @($m.parts | Where-Object { $_.id -eq 'HandL' })[0]
    Check ((Near-Vec $hand.world_bounds_m.min @(0.25, -0.1, 0.78)) -and (Near-Vec $hand.world_bounds_m.max @(0.35, 0.1, 0.82))) 'hand bounds follow the 90 degree rotation and translation'
    Check ((Near $hand.height_m 0.04) -and -not $hand.side_flagged -and $hand.source_hash.unchanged) 'hand height, side and source hash'
    $staff = @($m.parts | Where-Object { $_.id -eq 'Staff' })[0]
    Check ($staff.pivot.rule -eq 'hand_item_grip' -and $staff.pivot.passed -and (Near-Vec $staff.landmarks_world_m.working_end @(-0.4, 0, 1.4))) 'hand item grip pivot validated and landmark placed'
    $body = @($m.parts | Where-Object { $_.id -eq 'Body' })[0]
    Check ($body.pivot.rule -eq 'none' -and (Near $m.summary.overall_height_m 1.8)) 'anatomy has no pivot rule; overall height measured'
    Check ($m.summary.side_findings -eq 0 -and $m.summary.changed_sources -eq 0) 'no side findings or changed sources'

    $wrongPath = Join-Path $work 'wrong-side.json'
    $wrong = Op @('assembly.measure', '--source', "assembly=$(Join-Path $set 'assembly-wrong-side.json')", '--output', $wrongPath)
    $w = Read-Json $wrongPath
    Check ($wrong.Code -eq 2 -and -not $w.diagnostics_pass) 'left part on the right side fails the measure (exit 2)'
    Check (@($w.side_findings).Count -eq 1 -and $w.side_findings[0].part_id -eq 'HandL' -and $w.side_findings[0].issue -match 'opposite side') 'the misplaced left hand is flagged'
    Check ($w.assembly.head_revision -eq 4) 'the head revision is measured'

    $escape = Op @('assembly.measure', '--source', "assembly=$(Join-Path $set 'assembly-traversal.json')")
    Check ($escape.Code -eq 1 -and $escape.Err -match "'\.\.' segments are rejected") 'part path traversal rejected'

    $applyDir = Join-Path $work 'applied'
    $apply = Op @('assembly.apply', '--source', "assembly=$(Join-Path $set 'assembly.json')", '--output-dir', $applyDir)
    Check ($apply.Code -eq 0) 'apply succeeds (exit 0)'
    $a = Read-Json (Join-Path $applyDir 'report.json')
    Check ($a.assembled.round_trip_verified -and $a.assembled.material_domains -eq 3 -and $a.assembled.triangles -eq 36) 'assembled GLB reload-verified with one material domain per part'
    Check ($a.assembled.sha256 -eq (Hash (Join-Path $applyDir 'assembled.glb'))) 'assembled GLB hash reported'
    $placements = Read-Json (Join-Path $applyDir 'placements.json')
    Check (@($placements.parts).Count -eq 3 -and $placements.parts[1].id -eq 'HandL' -and $placements.parts[1].source_sha256 -eq $partHashes[$parts[1]]) 'placements record each source hash'
    Check ((Near-Vec $placements.parts[1].world_bounds_m.min @(0.25, -0.1, 0.78)) -and (Near $placements.parts[1].transform.translation_m[0] 0.3)) 'placements record transform and bounds'
    foreach ($part in $parts) { Check ((Hash $part) -eq $partHashes[$part]) "apply leaves $([IO.Path]::GetFileName($part)) unchanged" }
    Check (@($a.sources_after_write | Where-Object { -not $_.unchanged }).Count -eq 0) 'apply rehashes every source after writing'

    $validatePath = Join-Path $work 'validate.json'
    $validate = Op @('geometry.validate', (Join-Path $applyDir 'assembled.glb'), '--output', $validatePath)
    $v = Read-Json $validatePath
    Check ($validate.Code -eq 0 -and $v.summary.triangles -eq 36 -and $v.summary.components -eq 3) 'geometry.validate reads every assembled part'
    Check ((Near $v.summary.bounds_m.min[0] $m.summary.overall_bounds_m.min[0]) -and (Near $v.summary.bounds_m.max[1] $m.summary.overall_bounds_m.max[2])) 'assembled GLB is the measured assembly in glTF Y-up'
    $again = Op @('assembly.apply', '--source', "assembly=$(Join-Path $set 'assembly.json')", '--output-dir', $applyDir)
    Check ($again.Code -eq 1 -and $again.Err -match 'already exists') 'apply never overwrites an output directory'

    # ---- assembly.evidence: six saved orthographic depth views, transforms, source hashes, covered cuts ----
    function Evidence([string]$Document, [string]$Name) {
        $dir = Join-Path $work "evidence-$Name"
        $run = Op @('assembly.evidence', '--source', "assembly=$(Join-Path $set $Document)", '--output-dir', $dir, '--size', '128')
        if ($run.Code -eq 1) { return @{ Code = 1; Err = $run.Err } }
        return @{ Code = $run.Code; Dir = $dir; Report = (Read-Json (Join-Path $dir 'report.json')) }
    }
    $ev = Evidence 'assembly.json' 'plain'
    Check ($ev.Code -eq 0 -and $ev.Report.diagnostics_pass) 'evidence passes on the correct assembly (exit 0)'
    $e = $ev.Report
    $viewNames = @('front', 'back', 'left', 'right', 'front_three_quarter', 'rear_three_quarter')
    Check ((@($e.views | ForEach-Object { $_.view }) -join ',') -eq ($viewNames -join ',')) 'six fixed views in order'
    foreach ($view in $e.views) {
        $png = Join-Path $ev.Dir $view.file
        $bytes = [IO.File]::ReadAllBytes($png)
        Check ((Hash $png) -eq $view.sha256 -and $view.size_px -eq 128 -and $view.covered_pixels -gt 0 -and $bytes[1] -eq 0x50 -and $bytes[24] -eq 16 -and $bytes[25] -eq 0) "$($view.view).png: hash, 16-bit grey PNG, coverage"
    }
    Check (@($e.views | ForEach-Object { $_.pixel_size_m } | Select-Object -Unique).Count -eq 1) 'every view shares one metre scale'
    Check ($e.views[2].visible_pixels_by_part['HandL'] -gt 0 -and $e.views[0].visible_pixels_by_part['Staff'] -gt 0) 'left view sees the left hand; front sees the staff'
    $hand = @($e.evidence_parts | Where-Object { $_.id -eq 'HandL' })[0]
    Check ((Near $hand.transform.translation_m[0] 0.3) -and $hand.source_sha256.recorded -eq $partHashes[$parts[1]] -and $hand.source_sha256.unchanged -and $hand.shown -eq 'source') 'evidence records transform and source hash per part'
    foreach ($part in $parts) { Check ((Hash $part) -eq $partHashes[$part]) "evidence leaves $([IO.Path]::GetFileName($part)) unchanged" }
    Check (@($e.sources_after_write | Where-Object { -not $_.unchanged }).Count -eq 0) 'evidence rehashes every source after writing'
    $ev2 = Evidence 'assembly.json' 'again'
    $same = $true
    for ($i = 0; $i -lt 6; $i++) { if ($ev2.Report.views[$i].sha256 -ne $e.views[$i].sha256) { $same = $false } }
    Check $same 'evidence images are byte-identical on a second run'

    $robeHash = Hash (Join-Path $set 'robe.glb')
    $cutHash = Hash (Join-Path $set 'body-cut.glb')
    $evCut = Evidence 'assembly-cut.json' 'cut'
    Check ($evCut.Code -eq 0 -and $evCut.Report.diagnostics_pass -and $evCut.Report.summary.cut_failures -eq 0) 'evidence passes with a deletion-only covered cut'
    $cutBody = @($evCut.Report.evidence_parts | Where-Object { $_.id -eq 'Body' })[0]
    Check ($cutBody.shown -eq 'cut derivative' -and $cutBody.cut.passed -and $cutBody.cut.removed_triangles -eq 2 -and $cutBody.cut.foreign_triangles -eq 0 -and $cutBody.triangles_shown -eq 10) 'the Body is shown as its recorded derivative'
    Check ($cutBody.source_sha256.recorded -eq $partHashes[$parts[0]] -and $cutBody.source_sha256.unchanged -and $cutBody.cut.current_sha256 -eq $cutHash -and (@($cutBody.cut.covered_by) -join ',') -eq 'Robe') 'source and derivative hashes, covering part recorded'
    Check ((Hash $parts[0]) -eq $partHashes[$parts[0]] -and (Hash (Join-Path $set 'robe.glb')) -eq $robeHash -and (Hash (Join-Path $set 'body-cut.glb')) -eq $cutHash) 'only the derivative differs from the source; evidence changes no file'
    $evBad = Evidence 'assembly-cut-tampered.json' 'tampered'
    $badBody = @($evBad.Report.evidence_parts | Where-Object { $_.id -eq 'Body' })[0]
    Check ($evBad.Code -eq 2 -and -not $evBad.Report.diagnostics_pass -and -not $badBody.cut.deletion_only -and $badBody.cut.foreign_triangles -gt 0) 'a derivative that moved geometry fails (exit 2)'
    Check (@($badBody.cut.failures | Where-Object { $_ -match 'changed since the cut was recorded' }).Count -eq 1) 'a derivative whose hash differs from the record fails'
    $cutApply = Join-Path $work 'applied-cut'
    Check ((Op @('assembly.apply', '--source', "assembly=$(Join-Path $set 'assembly-cut.json')", '--output-dir', $cutApply)).Code -eq 0) 'apply of the cut assembly'
    $ca = Read-Json (Join-Path $cutApply 'report.json')
    $cp = Read-Json (Join-Path $cutApply 'placements.json')
    Check ($ca.assembled.triangles -eq 46 -and $cp.parts[0].cut.derivative_sha256 -eq $cutHash) 'apply assembles the derivative and records the cut in placements'

    # ---- job service: tree sources run on a snapshot of the files they reference ----
    $root = Join-Path $work 'root'
    [IO.Directory]::CreateDirectory($root) | Out-Null
    $rootCreature = Join-Path $root 'Creature'
    Check ((Invoke-Owned $ReferencesFixture @('--write-fixture', $rootCreature)).Code -eq 0) 'job root reference fixture written'
    Copy-Item -LiteralPath $humanoid -Destination (Join-Path $root 'humanoid.json')
    Copy-Item -LiteralPath $set -Destination (Join-Path $root 'set') -Recurse
    $rootBefore = @{}
    Get-ChildItem -LiteralPath $rootCreature, (Join-Path $root 'set') -Recurse -File | ForEach-Object { $rootBefore[$_.FullName] = Hash $_.FullName }
    foreach ($copy in @('Escape', 'Junction', 'Big', 'Wide', 'Many', 'Changed')) {
        Copy-Item -LiteralPath $rootCreature -Destination (Join-Path $root $copy) -Recurse
    }
    function Edit-Package([string]$Dir, [scriptblock]$Change) {
        $path = Join-Path $root "$Dir/Concept/reference-package.json"
        $doc = Read-Json $path
        & $Change $doc
        Set-Content -LiteralPath $path -Value ($doc | ConvertTo-Json -Depth 20) -NoNewline
    }
    function New-Sized([string]$Path, [long]$Bytes) { $s = [IO.File]::Create($Path); try { $s.SetLength($Bytes) } finally { $s.Dispose() } }
    $outsideDir = Join-Path $work 'outside-dir'
    [IO.Directory]::CreateDirectory($outsideDir) | Out-Null
    $anyImage = Join-Path $rootCreature ((Read-Json (Join-Path $rootCreature 'Concept/reference-package.json')).canonical)
    Copy-Item -LiteralPath $anyImage -Destination (Join-Path $outsideDir 'outside.png')
    Copy-Item -LiteralPath $anyImage -Destination (Join-Path $work 'outside.png')
    Edit-Package 'Escape' { param($d) $d.anatomy['back'] = 'Concept/../../outside.png' }
    $null = New-Item -ItemType Junction -Path (Join-Path $root 'Junction/Concept/linked') -Target $outsideDir
    Edit-Package 'Junction' { param($d) $d.equipped['linked'] = 'Concept/linked/outside.png' }
    New-Sized (Join-Path $root 'Big/Concept/big.png') (65MB)
    Edit-Package 'Big' { param($d) $d.equipped['big'] = 'Concept/big.png' }
    for ($i = 0; $i -lt 5; $i++) { New-Sized (Join-Path $root "Wide/Concept/wide$i.png") (60MB) }
    Edit-Package 'Wide' { param($d) for ($i = 0; $i -lt 5; $i++) { $d.equipped["wide$i"] = "Concept/wide$i.png" } }
    Edit-Package 'Many' { param($d) $first = $d.canonical; for ($i = 0; $i -lt 513; $i++) { $d.equipped["many$i"] = $first } }
    Copy-Item -LiteralPath $set -Destination (Join-Path $root 'altered') -Recurse
    Copy-Item -LiteralPath (Join-Path $root 'altered/staff.glb') -Destination (Join-Path $root 'altered/hand.glb') -Force
    Copy-Item -LiteralPath (Join-Path $fixtureDir 'outside.glb') -Destination (Join-Path $outsideDir 'outside.glb')
    $null = New-Item -ItemType Junction -Path (Join-Path $root 'set/linked') -Target $outsideDir
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
    $listener.Start(); $ctx.Port = $listener.LocalEndpoint.Port; $listener.Stop()
    $server = Start-Owned $Exe @('serve', '--root', $root, '--store', (Join-Path $work 'store'), '--port', "$($ctx.Port)") @{ UZASSET_TOKEN = $ctx.Token }
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $up = $false
    while (-not $up -and $timer.Elapsed.TotalSeconds -lt 10 -and -not $server.Process.HasExited) {
        try { $up = (Request GET '/health').Status -eq 200 } catch { Start-Sleep -Milliseconds 30 }
    }
    Check $up 'service starts'
    $registry = (Request GET '/v1/operations').Json.operations
    foreach ($name in @('references.readiness', 'assembly.measure', 'assembly.apply', 'assembly.evidence')) {
        $entry = @($registry | Where-Object { $_.name -eq $name })[0]
        Check ($null -ne $entry -and @($entry.capabilities) -contains 'requires_tree_snapshot') "registry lists $name with requires_tree_snapshot"
    }
    $applyEntry = @($registry | Where-Object { $_.name -eq 'assembly.apply' })[0]
    Check ($applyEntry.writes_outputs -and $applyEntry.parameters_schema.properties.ContainsKey('side_tolerance_m')) 'assembly.apply declares outputs and parameters'
    $store = Join-Path $work 'store'
    $accepted = 0

    # Readiness through the job service equals the CLI (source paths aside); the tree is hashed into the receipt.
    $cliReady = Readiness (Join-Path $root 'Creature/Concept/reference-package.json') (Join-Path $root 'humanoid.json') 'root-ready'
    Check ($cliReady.Code -eq 0 -and $cliReady.Report.ready) 'CLI readiness of the job root tree is ready'
    $readyBody = Readiness-Body 'Creature' 'job-ready'
    $submitted = Request POST '/v1/jobs' $readyBody
    Check ($submitted.Status -eq 202) 'readiness job accepted'; $accepted++
    $done = Wait-Job $submitted.Json.id
    Check ($done.state -eq 'succeeded') 'readiness job succeeds on its tree snapshot'
    $jobReport = (Request GET "/v1/jobs/$($done.id)/report").Json
    Check ((Comparable $jobReport) -ceq (Comparable $cliReady.Report)) 'readiness job report equals the CLI report'
    $tree = $done.source_trees.manifest
    Check ($tree.root -eq 'Creature' -and $tree.source -eq 'Concept/reference-package.json' -and @($tree.files).Count -ge 10) 'receipt records the manifest tree root, source and files'
    $treeOk = $true
    foreach ($file in $tree.files) {
        $live = Join-Path $root "Creature/$($file.path)"
        if ($file.ContainsKey('missing') -or (Hash $live) -ne $file.sha256 -or (Get-Item -LiteralPath $live).Length -ne $file.bytes) { $treeOk = $false }
    }
    Check $treeOk 'receipt records the SHA-256 and size of every referenced file'
    Check (-not $done.ContainsKey('source_sha256')) 'multi-source receipt stays in the existing shape'
    $replay = Request POST '/v1/jobs' $readyBody
    Check ($replay.Status -eq 202 -and $replay.Json.id -eq $done.id) 'unchanged tree replays the same job'

    # assembly.measure and assembly.apply jobs equal the CLI; apply publishes the same outputs.
    $cliMeasure = Join-Path $work 'root-measure.json'
    Check ((Op @('assembly.measure', '--source', "assembly=$(Join-Path $root 'set/assembly.json')", '--output', $cliMeasure)).Code -eq 0) 'CLI measure of the job root assembly'
    $submitted = Request POST '/v1/jobs' (Assembly-Body 'assembly.measure' 'set/assembly.json' 'job-measure')
    Check ($submitted.Status -eq 202) 'measure job accepted'; $accepted++
    $done = Wait-Job $submitted.Json.id
    Check ($done.state -eq 'succeeded' -and $done.source_trees.assembly.root -eq 'set' -and @($done.source_trees.assembly.files).Count -eq 3) 'measure job succeeds with its three parts snapshotted'
    Check ((Comparable (Request GET "/v1/jobs/$($done.id)/report").Json) -ceq (Comparable (Read-Json $cliMeasure))) 'measure job report equals the CLI report'

    $cliApply = Join-Path $work 'root-applied'
    Check ((Op @('assembly.apply', '--source', "assembly=$(Join-Path $root 'set/assembly.json')", '--output-dir', $cliApply)).Code -eq 0) 'CLI apply of the job root assembly'
    $submitted = Request POST '/v1/jobs' (Assembly-Body 'assembly.apply' 'set/assembly.json' 'job-apply')
    Check ($submitted.Status -eq 202) 'apply job accepted'; $accepted++
    $done = Wait-Job $submitted.Json.id
    Check ($done.state -eq 'succeeded' -and @($done.outputs).Count -eq 2) 'apply job publishes assembled.glb and placements.json'
    Check ((Comparable (Request GET "/v1/jobs/$($done.id)/report").Json) -ceq (Comparable (Read-Json (Join-Path $cliApply 'report.json')))) 'apply job report equals the CLI report'
    foreach ($output in $done.outputs) {
        $file = Join-Path $store "jobs/$($done.id)/outputs/$($output.name)"
        Check ((Hash $file) -eq $output.sha256 -and $output.sha256 -eq (Hash (Join-Path $cliApply $output.name))) "job $($output.name) equals its receipt and the CLI output"
    }
    Check (-not (Test-Path -LiteralPath (Join-Path $root 'set/assembled.glb'))) 'apply job writes nothing into the live tree'

    # assembly.evidence job: the cut derivative is snapshotted with the parts; outputs equal the CLI.
    $cliEvidence = Join-Path $work 'root-evidence'
    Check ((Op @('assembly.evidence', '--source', "assembly=$(Join-Path $root 'set/assembly-cut.json')", '--output-dir', $cliEvidence)).Code -eq 0) 'CLI evidence of the job root cut assembly'
    $submitted = Request POST '/v1/jobs' (Assembly-Body 'assembly.evidence' 'set/assembly-cut.json' 'job-evidence')
    Check ($submitted.Status -eq 202) 'evidence job accepted'; $accepted++
    $done = Wait-Job $submitted.Json.id
    Check ($done.state -eq 'succeeded' -and @($done.outputs).Count -eq 6 -and @($done.source_trees.assembly.files | Where-Object { $_.path -eq 'body-cut.glb' }).Count -eq 1) 'evidence job snapshots the derivative and publishes six views'
    Check ((Comparable (Request GET "/v1/jobs/$($done.id)/report").Json) -ceq (Comparable (Read-Json (Join-Path $cliEvidence 'report.json')))) 'evidence job report equals the CLI report'
    foreach ($output in $done.outputs) {
        $file = Join-Path $store "jobs/$($done.id)/outputs/$($output.name)"
        Check ((Hash $file) -eq $output.sha256 -and $output.sha256 -eq (Hash (Join-Path $cliEvidence $output.name))) "evidence job $($output.name) equals the CLI output"
    }

    # Outputs are published only on success: a part changed since it was recorded fails the apply.
    $submitted = Request POST '/v1/jobs' (Assembly-Body 'assembly.apply' 'altered/assembly.json' 'job-apply-changed')
    Check ($submitted.Status -eq 202) 'apply job on a changed part accepted'; $accepted++
    $done = Wait-Job $submitted.Json.id
    Check ($done.state -eq 'failed' -and -not $done.ContainsKey('outputs')) 'apply job on a changed part fails without outputs'
    Check (-not (Test-Path -LiteralPath (Join-Path $store "jobs/$($done.id)/outputs")) -and (Request GET "/v1/jobs/$($done.id)/report").Status -eq 409) 'failed apply publishes no output folder and no report'

    # Rejected trees: a reference outside the tree, a junction escape, oversize and too many files.
    foreach ($case in @(@{ Dir = 'Escape'; Code = 'source_tree_escape'; What = 'readiness reference outside Concept' },
                        @{ Dir = 'Junction'; Code = 'source_tree_escape'; What = 'readiness reference through a junction' },
                        @{ Dir = 'Big'; Code = 'source_tree_too_large'; What = 'referenced file over 64 MiB' },
                        @{ Dir = 'Wide'; Code = 'source_tree_too_large'; What = 'tree over 256 MiB' },
                        @{ Dir = 'Many'; Code = 'source_tree_too_large'; What = 'tree over 512 files' })) {
        $refused = Request POST '/v1/jobs' (Readiness-Body $case.Dir "refused-$($case.Dir)")
        Check ($refused.Status -eq 422 -and $refused.Json.error.code -eq $case.Code) "$($case.What) refused as $($case.Code)"
    }
    $refused = Request POST '/v1/jobs' (Assembly-Body 'assembly.measure' 'set/assembly-traversal.json' 'refused-traversal')
    Check ($refused.Status -eq 422 -and $refused.Json.error.code -eq 'source_tree_escape') "assembly part '..' path refused as source_tree_escape"
    $refused = Request POST '/v1/jobs' (Assembly-Body 'assembly.measure' 'set/assembly-linked.json' 'refused-linked')
    Check ($refused.Status -eq 422 -and $refused.Json.error.code -eq 'source_tree_escape') 'assembly part through a junction refused as source_tree_escape'
    Check (@(Get-ChildItem -LiteralPath (Join-Path $store 'jobs') -Directory).Count -eq $accepted) 'refused tree jobs leave no job folder'

    # A referenced file changed after submission is detected: the same request no longer replays the old job.
    $submitted = Request POST '/v1/jobs' (Readiness-Body 'Changed' 'job-changed')
    Check ($submitted.Status -eq 202) 'readiness job on the Changed tree accepted'; $accepted++
    $done = Wait-Job $submitted.Json.id
    Check ($done.state -eq 'succeeded' -and (Request GET "/v1/jobs/$($done.id)/report").Json.ready) 'readiness job on the Changed tree is ready'
    $image = Join-Path $root "Changed/$(@($done.source_trees.manifest.files)[0].path)"
    $stream = [IO.File]::Open($image, [IO.FileMode]::Append); $stream.WriteByte(0); $stream.Dispose()
    $conflict = Request POST '/v1/jobs' (Readiness-Body 'Changed' 'job-changed')
    Check ($conflict.Status -eq 409 -and $conflict.Json.error.code -eq 'source_tree_changed') 'replay after a referenced file changed is refused as source_tree_changed'
    Check ((Request GET "/v1/jobs/$($done.id)/report").Json.ready) 'the snapshot report is unaffected by the live change'
    $liveOk = $true
    foreach ($file in $rootBefore.Keys) { if ((Hash $file) -ne $rootBefore[$file]) { $liveOk = $false } }
    Check $liveOk 'jobs leave every live file of the Creature and set trees unchanged'

    Write-Output "Asset operation checks passed: $($ctx.Count)"
} finally {
    foreach ($record in $ctx.Processes) {
        try {
            if (-not $record.Process.HasExited) { $record.Process.Kill($true); $null = $record.Process.WaitForExit(5000) }
        } finally { $record.Process.Dispose() }
    }
    $ctx.Client.Dispose()
    $resolved = [IO.Path]::GetFullPath($work)
    $prefix = $workRoot.TrimEnd([IO.Path]::DirectorySeparatorChar) + [IO.Path]::DirectorySeparatorChar
    if (-not $resolved.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase) -or
        [IO.Path]::GetFileName($resolved) -notmatch '^[0-9a-f]{32}$') { throw 'Unsafe owned-fixture cleanup path' }
    if (Test-Path -LiteralPath $resolved) { Remove-Item -LiteralPath $resolved -Recurse -Force }
}
