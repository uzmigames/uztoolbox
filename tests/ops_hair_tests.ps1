param([Parameter(Mandatory = $true)][string]$Exe)
# Hair operation family through the generic CLI 'op' and the job service: hair.atlas (maps, slots.json, alpha
# diagnostics, seed determinism), hair.cards (cards.glb that geometry.validate accepts, crossings against a body box)
# hair.lod (reduced curves, kept area), hair.cards_glb (cards on the atlas as one MASK double-sided textured GLB) and
# hair.motion (cards posed with the body by its skeleton and rig.weights document; roots attached and not slipping) and
# hair.cards_skinned_glb (the cards_glb delivery skinned to that skeleton, verified by reimport and in motion).
# CLI and job reports and output bytes are equal.

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$workRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))
$work = Join-Path $workRoot ([Guid]::NewGuid().ToString('N'))
$ctx = @{ Count = 0; Token = [Guid]::NewGuid().ToString('N') + [Guid]::NewGuid().ToString('N');
    Exe = $Exe; Processes = [Collections.Generic.List[object]]::new();
    Root = (Join-Path $work 'assets'); Store = (Join-Path $work 'store');
    Client = [Net.Http.HttpClient]::new(); Port = 0 }
$ctx.Client.Timeout = [TimeSpan]::FromSeconds(10)
$ctx.Client.DefaultRequestHeaders.ConnectionClose = $true   # a new connection per request: the server closes an idle one after 2 s, which can drop a POST sent at that moment

function Check($Condition, [string]$Message) {
    if (-not $Condition) { throw "Assertion failed: $Message" }
    $ctx.Count++
}

function Start-Owned([string[]]$Arguments, [hashtable]$Environment = @{}) {
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $ctx.Exe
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
    $record = @{ Process = $process; Err = $process.StandardError.ReadToEndAsync(); Out = $process.StandardOutput.ReadToEndAsync() }
    $ctx.Processes.Add($record)
    return $record
}

function Run-Cli([string[]]$Arguments) {
    $record = Start-Owned $Arguments
    Check ($record.Process.WaitForExit(120000)) "CLI $($Arguments[1]) finishes"
    if ($record.Process.ExitCode -notin @(0, 2)) { throw "CLI $($Arguments -join ' ') failed: $($record.Err.Result)" }
    return $record.Process.ExitCode
}

function Read-Json([string]$Path) { return Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json -AsHashtable -Depth 64 }
function Hash([string]$Path) { return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }

function Free-Port {
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
    $listener.Start()
    try { return $listener.LocalEndpoint.Port } finally { $listener.Stop() }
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
            return @{ Status = [int]$response.StatusCode; Json = ($text | ConvertFrom-Json -AsHashtable -Depth 64); Text = $text }
        } finally { $response.Dispose() }
    } finally { $message.Dispose() }
}

function Start-Service {
    $ctx.Port = Free-Port
    $server = Start-Owned @('serve', '--root', $ctx.Root, '--store', $ctx.Store, '--port', "$($ctx.Port)") @{ UZASSET_TOKEN = $ctx.Token }
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt 10) {
        if ($server.Process.HasExited) { throw "Service exited: $($server.Err.Result)" }
        try { if ((Request GET '/health').Status -eq 200) { return $server } } catch { }
        Start-Sleep -Milliseconds 30
    }
    throw 'Service readiness timed out'
}

function Wait-Job([string]$Id) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt 120) {
        $result = Request GET "/v1/jobs/$Id"
        if ($result.Json.state -in @('succeeded', 'failed', 'cancelled')) { return $result.Json }
        Start-Sleep -Milliseconds 20
    }
    throw "Job $Id did not reach a terminal state"
}

# Reports compare equal except for the absolute paths of the read sources (CLI file vs job snapshot).
function Comparable($Report) {
    $copy = $Report | ConvertTo-Json -Depth 64 | ConvertFrom-Json -AsHashtable -Depth 64
    foreach ($field in @($copy.Keys)) {
        if ($field -like '*source_files') { foreach ($file in $copy[$field]) { $file.path = '' } }
    }
    return ($copy | ConvertTo-Json -Depth 64 -Compress)
}

# Closed axis-aligned box of half size H centred at the origin, outward counter-clockwise winding, no UVs.
function Write-Box([string]$Path, [double]$H) {
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    $corners = @(@(-1, -1, -1), @(1, -1, -1), @(1, 1, -1), @(-1, 1, -1), @(-1, -1, 1), @(1, -1, 1), @(1, 1, 1), @(-1, 1, 1))
    foreach ($c in $corners) { foreach ($k in $c) { $writer.Write([single]($k * $H)) } }
    $indices = @(0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7, 0, 4, 7, 0, 7, 3, 1, 2, 6, 1, 6, 5, 0, 1, 5, 0, 5, 4, 3, 7, 6, 3, 6, 2)
    foreach ($i in $indices) { $writer.Write([uint32]$i) }
    $bytes = $memory.ToArray()
    $writer.Dispose(); $memory.Dispose()
    $doc = @{
        asset = @{ version = '2.0' }; scene = 0; scenes = @(@{ nodes = @(0) }); nodes = @(@{ mesh = 0 })
        meshes = @(@{ primitives = @(@{ attributes = @{ POSITION = 0 }; indices = 1; mode = 4 }) })
        buffers = @(@{ byteLength = $bytes.Length })
        bufferViews = @(@{ buffer = 0; byteOffset = 0; byteLength = 96 }, @{ buffer = 0; byteOffset = 96; byteLength = 144 })
        accessors = @(@{ bufferView = 0; componentType = 5126; count = 8; type = 'VEC3'; min = @(-$H, -$H, -$H); max = @($H, $H, $H) },
            @{ bufferView = 1; componentType = 5125; count = 36; type = 'SCALAR' })
    }
    $json = [Text.Encoding]::UTF8.GetBytes(($doc | ConvertTo-Json -Depth 20 -Compress))
    $jsonSize = [int]([Math]::Ceiling($json.Length / 4.0) * 4)
    $file = [IO.File]::Create($Path)
    $writer = [IO.BinaryWriter]::new($file)
    try {
        foreach ($value in [uint32[]]@(0x46546C67, 2, (28 + $jsonSize + $bytes.Length), $jsonSize, 0x4E4F534A)) { $writer.Write($value) }
        $writer.Write([byte[]]$json)
        for ($i = $json.Length; $i -lt $jsonSize; $i++) { $writer.Write([byte]32) }
        $writer.Write([uint32]$bytes.Length); $writer.Write([uint32]0x004E4942); $writer.Write([byte[]]$bytes)
    } finally { $writer.Dispose(); $file.Dispose() }
    return Hash $Path
}

function Strand([string]$Group, $Points, [int]$Slot) {
    return [ordered]@{ group = $Group; points = $Points; root_width_m = 0.04; tip_width_m = 0.01; root_taper_fraction = 0.1;
        root_taper_start = 0.35; cut_fraction = 1.0; slot = $Slot }
}

# Strands rooted on the top face (y = 0.5) of the box, leaning outward and up; the crossing set adds one strand
# that climbs, then dives back through the top face into the box; the floating set adds one rooted 6 cm above it.
function Write-Curves([string]$Path, [bool]$Crossing, [bool]$Floating = $false) {
    $strands = [Collections.Generic.List[object]]::new()
    foreach ($x in @(-0.3, -0.1, 0.1, 0.3)) {
        $strands.Add((Strand 'mane' @(@($x, 0.5, 0.0), @(($x + 0.05), 0.65, 0.05), @(($x + 0.15), 0.8, 0.12), @(($x + 0.3), 0.9, 0.2)) -1))
    }
    foreach ($z in @(-0.2, 0.2)) {
        $strands.Add((Strand 'forelock' @(@(0.0, 0.5, $z), @(0.05, 0.6, ($z * 1.5)), @(0.1, 0.7, ($z * 2.0))) 1))
    }
    if ($Crossing) {
        $strands.Add((Strand 'tail' @(@(0.2, 0.5, -0.3), @(0.2, 0.8, -0.3), @(0.0, 0.8, -0.3), @(-0.2, 0.2, -0.3)) 0))
    }
    if ($Floating) {
        $strands.Add((Strand 'mane' @(@(0.0, 0.56, -0.3), @(0.05, 0.7, -0.35), @(0.1, 0.85, -0.4)) 0))
    }
    $doc = [ordered]@{ schema = 'uzasset.hair_curves/1'; units = 'm';
        atlas_slots = @(0..3 | ForEach-Object { [ordered]@{ u_min = $_ / 4.0; u_max = ($_ + 1) / 4.0; root_v = 1.0; tip_v = 0.0 } });
        strands = $strands }
    [IO.File]::WriteAllText($Path, ($doc | ConvertTo-Json -Depth 20), [Text.UTF8Encoding]::new($false))
    return Hash $Path
}

# PNG signature and IHDR: width, height, bit depth and colour type.
function Png-Header([string]$Path) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    $signature = [byte[]](0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A)
    for ($i = 0; $i -lt 8; $i++) { if ($bytes[$i] -ne $signature[$i]) { return $null } }
    if ([Text.Encoding]::ASCII.GetString($bytes, 12, 4) -ne 'IHDR') { return $null }
    $be = { param($at) ([uint32]$bytes[$at] -shl 24) -bor ([uint32]$bytes[$at + 1] -shl 16) -bor ([uint32]$bytes[$at + 2] -shl 8) -bor [uint32]$bytes[$at + 3] }
    return @{ Width = (& $be 16); Height = (& $be 20); Depth = $bytes[24]; Colour = $bytes[25] }
}

function Glb-Json([string]$Path) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    $length = [BitConverter]::ToUInt32($bytes, 12)
    return [Text.Encoding]::UTF8.GetString($bytes, 20, $length) | ConvertFrom-Json -AsHashtable -Depth 64
}

function Job-Body([string]$Operation, [string]$Key, $Options, $Sources) {
    return @{ schema_version = 1; operation = $Operation; operation_version = 1; idempotency_key = $Key;
        timeout_ms = 120000; options = $Options; sources = $Sources }
}

$maps = @('Hair_BaseColor.png', 'Hair_Opacity.png', 'Hair_Depth.png', 'Hair_ID.png', 'Hair_RootTip.png')
try {
    [IO.Directory]::CreateDirectory($ctx.Root) | Out-Null
    $bodyHash = Write-Box (Join-Path $ctx.Root 'body box.glb') 0.5
    $curvesHash = Write-Curves (Join-Path $ctx.Root 'curves.json') $false
    $crossingHash = Write-Curves (Join-Path $ctx.Root 'crossing.json') $true
    $null = Write-Curves (Join-Path $ctx.Root 'floating.json') $false $true
    $atlasFlags = @('--width', '256', '--height', '128', '--slots', '4', '--columns', '2', '--padding', '8',
        '--strands-per-slot', '12', '--seed', '7')

    # hair.atlas: maps and slots.json; the same seed writes the same bytes.
    $atlasA = Join-Path $work 'atlas-a'
    $atlasB = Join-Path $work 'atlas-b'
    Check ((Run-Cli (@('op', 'hair.atlas', '--output-dir', $atlasA) + $atlasFlags)) -eq 0) 'hair.atlas passes'
    Check ((Run-Cli (@('op', 'hair.atlas', '--output-dir', $atlasB) + $atlasFlags)) -eq 0) 'hair.atlas repeat passes'
    $atlasReport = Read-Json (Join-Path $atlasA 'report.json')
    Check ($atlasReport.diagnostics_pass -and @($atlasReport.summary.transparent_slots).Count -eq 0 -and
        @($atlasReport.summary.bleeding_slots).Count -eq 0) 'atlas has no transparent or bleeding slots'
    Check ((@($atlasReport.files) -join ',') -eq (($maps + 'slots.json') -join ',')) 'atlas report lists its files'
    foreach ($map in $maps) {
        $header = Png-Header (Join-Path $atlasA $map)
        Check ($null -ne $header -and $header.Width -eq 256 -and $header.Height -eq 128 -and $header.Depth -eq 16) "$map PNG header"
        Check ($header.Colour -eq $(if ($map -eq 'Hair_BaseColor.png') { 2 } else { 0 })) "$map colour type"
    }
    $slots = Read-Json (Join-Path $atlasA 'slots.json')
    Check ($slots.schema -eq 'uzasset.hair_atlas/1' -and @($slots.slots).Count -eq 4 -and $slots.width -eq 256) 'slots.json matches the slot count'
    Check (@($atlasReport.diagnostics.slots).Count -eq 4 -and $atlasReport.summary.slots -eq 4) 'atlas diagnostics cover every slot'
    foreach ($name in ($maps + @('slots.json', 'report.json'))) {
        Check ((Hash (Join-Path $atlasA $name)) -eq (Hash (Join-Path $atlasB $name))) "same seed same bytes: $name"
    }
    $atlasC = Join-Path $work 'atlas-c'
    Check ((Run-Cli (@('op', 'hair.atlas', '--output-dir', $atlasC, '--width', '256', '--height', '128', '--slots', '4',
        '--columns', '2', '--padding', '8', '--strands-per-slot', '12', '--seed', '8'))) -eq 0) 'hair.atlas other seed passes'
    Check ((Hash (Join-Path $atlasA 'Hair_Opacity.png')) -ne (Hash (Join-Path $atlasC 'Hair_Opacity.png'))) 'another seed changes the opacity'
    Copy-Item -LiteralPath (Join-Path $atlasA 'slots.json') -Destination (Join-Path $ctx.Root 'slots.json')
    $slotsHash = Hash (Join-Path $ctx.Root 'slots.json')

    # hair.cards: clean cards pass; cards.glb reloads and geometry.validate accepts it.
    $cardsDir = Join-Path $work 'cards'
    $cardSources = @('--source', "curves=$(Join-Path $ctx.Root 'curves.json')", '--source', "body=$(Join-Path $ctx.Root 'body box.glb')",
        '--source', "slots=$(Join-Path $ctx.Root 'slots.json')")
    Check ((Run-Cli (@('op', 'hair.cards', '--output-dir', $cardsDir, '--seed', '3', '--segments', '6') + $cardSources)) -eq 0) 'hair.cards passes'
    $cardsReport = Read-Json (Join-Path $cardsDir 'report.json')
    Check ($cardsReport.summary.cards -eq 6 -and $cardsReport.summary.triangles -eq 72) 'six cards of six segments'
    Check ($cardsReport.summary.total_crossings -eq 0 -and $cardsReport.summary.reversed_cards -eq 0 -and
        $cardsReport.summary.detached_cards -eq 0) 'clean cards: no crossings, reversals or detached roots'
    Check ($cardsReport.diagnostics.groups.mane.cards -eq 4 -and $cardsReport.diagnostics.groups.forelock.cards -eq 2) 'per-group counts'
    Check ($cardsReport.diagnostics.max_root_distance_m -le 1e-9) 'roots sit on the body'
    Check ($cardsReport.summary.rig_ready -and @($cardsReport.summary.rig_ready_blockers).Count -eq 0 -and
        $cardsReport.summary.tangent_discontinuous_cards -eq 0) 'clean cards are rig-ready by measurement'
    Check ($cardsReport.support.support_domain -eq -1 -and $cardsReport.support.support_triangles -eq 12 -and
        [Math]::Abs($cardsReport.support.support_area_m2 - 6.0) -le 1e-6 -and $cardsReport.support.coverage -eq 0 -and
        $cardsReport.support.coverage_radius_m -eq 0.02) 'whole-body support: 12 triangles, 6 m^2; no 1 m triangle centroid within 2 cm of a root'
    $cardBounds = $cardsReport.diagnostics.bounds
    Check ($cardBounds.min[1] -ge 0.5 - 1e-9 -and $cardBounds.max[1] -le 0.9 + 0.005 -and
        $null -ne $cardsReport.diagnostics.cards[0].tangent) 'bundle bounds from the top face to the tips plus half the tip width; per-card tangent diagnostics'
    Check ($cardsReport.source_files[0].sha256 -eq $curvesHash -and $cardsReport.body_source_files[0].sha256 -eq $bodyHash -and
        $cardsReport.slots_source_files[0].sha256 -eq $slotsHash) 'cards report names every source hash'
    Check ($cardsReport.glb.round_trip_ok -and (@($cardsReport.files) -join ',') -eq 'cards.glb') 'cards.glb reload-verified'
    $glb = Glb-Json (Join-Path $cardsDir 'cards.glb')
    Check ($glb.materials[0].name -eq 'hair' -and $glb.meshes[0].primitives[0].attributes.ContainsKey('TEXCOORD_0') -and
        $glb.meshes[0].primitives[0].attributes.ContainsKey('NORMAL')) 'cards.glb has the hair material, UVs and normals'
    foreach ($card in $cardsReport.cards) { Check ($card.slot -ge 0 -and $card.slot -lt 4) 'card slot inside the atlas' }
    $validate = Join-Path $work 'cards-validate.json'
    Check ((Run-Cli @('op', 'geometry.validate', (Join-Path $cardsDir 'cards.glb'), '--output', $validate)) -eq 0) 'geometry.validate passes on cards.glb'
    Check ((Read-Json $validate).summary.triangles -eq 72) 'validated cards triangle count'
    $again = Join-Path $work 'cards-again'
    Check ((Run-Cli (@('op', 'hair.cards', '--output-dir', $again, '--seed', '3', '--segments', '6') + $cardSources)) -eq 0) 'hair.cards repeat'
    Check ((Hash (Join-Path $cardsDir 'cards.glb')) -eq (Hash (Join-Path $again 'cards.glb'))) 'same seed same cards.glb bytes'

    # A strand diving through the body is reported and fails the operation.
    $crossDir = Join-Path $work 'cross'
    $crossSources = @('--source', "curves=$(Join-Path $ctx.Root 'crossing.json')", '--source', "body=$(Join-Path $ctx.Root 'body box.glb')",
        '--source', "slots=$(Join-Path $ctx.Root 'slots.json')")
    Check ((Run-Cli (@('op', 'hair.cards', '--output-dir', $crossDir) + $crossSources)) -eq 2) 'crossing cards exit 2'
    $crossReport = Read-Json (Join-Path $crossDir 'report.json')
    Check (-not $crossReport.diagnostics_pass -and $crossReport.summary.total_crossings -gt 0) 'crossings reported'
    Check ($crossReport.diagnostics.groups.tail.crossing_cards -eq 1 -and $crossReport.diagnostics.groups.mane.crossings -eq 0) 'crossing isolated to the tail card'
    Check (-not $crossReport.summary.rig_ready -and (@($crossReport.summary.rig_ready_blockers) -join ';') -like 'body_crossings:*') 'crossings block rig-ready'

    # A root floating 6 cm above the body: measured, reported and never rig-ready.
    $floatDir = Join-Path $work 'floating'
    Check ((Run-Cli (@('op', 'hair.cards', '--output-dir', $floatDir, '--source', "curves=$(Join-Path $ctx.Root 'floating.json')",
        '--source', "body=$(Join-Path $ctx.Root 'body box.glb')", '--source', "slots=$(Join-Path $ctx.Root 'slots.json')"))) -eq 2) 'floating root exits 2'
    $floatReport = Read-Json (Join-Path $floatDir 'report.json')
    Check (-not $floatReport.summary.rig_ready -and $floatReport.summary.detached_cards -eq 1 -and
        [Math]::Abs($floatReport.diagnostics.cards[6].root_distance_m - 0.06) -le 1e-6 -and
        (@($floatReport.summary.rig_ready_blockers) -join ';') -like 'detached_roots: 1 card(s), max root distance 0.06*') 'floating root measured at 6 cm and blocks rig-ready'

    # Declared support by material domain: domain 0 is the whole box; a domain the body lacks is refused.
    $domainDir = Join-Path $work 'cards-domain'
    Check ((Run-Cli (@('op', 'hair.cards', '--output-dir', $domainDir, '--seed', '3', '--segments', '6', '--support-domain', '0', '--coverage-radius', '0.3') + $cardSources)) -eq 0) 'support domain 0 passes'
    $domainSupport = (Read-Json (Join-Path $domainDir 'report.json')).support
    Check ($domainSupport.support_triangles -eq 12 -and [Math]::Abs($domainSupport.covered_area_m2 - 1.0) -le 1e-6 -and
        [Math]::Abs($domainSupport.coverage - 1.0 / 6.0) -le 1e-6) 'support domain 0 selects the box; at 0.3 m the roots cover the top face (1/6)'
    $noDomain = Start-Owned (@('op', 'hair.cards', '--output-dir', (Join-Path $work 'no-domain'), '--support-domain', '5') + $cardSources)
    Check ($noDomain.Process.WaitForExit(30000) -and $noDomain.Process.ExitCode -notin @(0, 2)) 'support domain without triangles refused'
    Check (-not (Test-Path -LiteralPath (Join-Path $work 'no-domain'))) 'refused support domain writes nothing'

    # hair.contracts: implemented and refused delivery formats.
    $contractsDir = Join-Path $work 'contracts'
    Check ((Run-Cli @('op', 'hair.contracts', '--output-dir', $contractsDir)) -eq 0) 'hair.contracts passes'
    $contracts = Read-Json (Join-Path $contractsDir 'hair_delivery_contracts.json')
    $formats = @{}
    foreach ($f in $contracts.formats) { $formats[$f.id] = $f }
    Check ($contracts.schema -eq 'uzasset.hair_delivery_contracts/1' -and $contracts.engine_import_verified -eq $false) 'contracts state engine import is not verified'
    Check ($formats['cards_glb'].status -eq 'implemented' -and $formats['cards_glb'].operation -eq 'hair.cards_glb' -and
        $formats['cards_glb'].limits.alpha_mode -eq 'MASK') 'cards_glb implemented by hair.cards_glb'
    Check ($formats['cards_skinned_glb'].status -eq 'implemented' -and $formats['cards_skinned_glb'].operation -eq 'hair.cards_skinned_glb') 'cards_skinned_glb implemented by hair.cards_skinned_glb'
    Check ($formats['groom_alembic'].status -eq 'not_implemented' -and $null -eq $formats['groom_alembic'].operation -and
        $formats['groom_alembic'].refusal -like 'not implemented*') 'groom declared and refused honestly'

    # hair.lod: half the cards per group, area kept.
    $lodDir = Join-Path $work 'lod'
    Check ((Run-Cli @('op', 'hair.lod', '--source', "curves=$(Join-Path $ctx.Root 'curves.json')", '--output-dir', $lodDir,
        '--card-ratio', '0.5')) -eq 0) 'hair.lod passes'
    $lodReport = Read-Json (Join-Path $lodDir 'report.json')
    $lodCurves = Read-Json (Join-Path $lodDir 'curves_lod.json')
    Check ($lodCurves.schema -eq 'uzasset.hair_curves/1' -and @($lodCurves.strands).Count -eq 3) 'LOD keeps 2 mane + 1 forelock strands'
    Check ($lodReport.lod.groups.mane.cards_after -eq 2 -and $lodReport.lod.groups.forelock.cards_after -eq 1) 'LOD per-group counts'
    Check ([Math]::Abs($lodReport.summary.area_after_m2 - $lodReport.summary.area_before_m2) -le 1e-9) 'LOD keeps the card area'

    # hair.cards_glb: the cards on the atlas slots delivered as one textured GLB (MASK, double-sided, straight RGBA atlas).
    $cgFlags = $atlasFlags + @('--card-seed', '3', '--segments', '6', '--alpha-cutoff', '0.4')
    $cgSources = @('--source', "curves=$(Join-Path $ctx.Root 'curves.json')", '--source', "body=$(Join-Path $ctx.Root 'body box.glb')")
    $cgDir = Join-Path $work 'cards-glb'
    Check ((Run-Cli (@('op', 'hair.cards_glb', '--output-dir', $cgDir) + $cgFlags + $cgSources)) -eq 0) 'hair.cards_glb passes'
    $cg = Read-Json (Join-Path $cgDir 'report.json')
    Check ($cg.diagnostics_pass -and $cg.sources_preserved -and $cg.verification.ok -and $cg.verification.image_bound -and
        $cg.verification.geometry_round_trip) 'cards_glb verified by reimport, sources preserved'
    Check ((Hash (Join-Path $ctx.Root 'curves.json')) -eq $curvesHash -and (Hash (Join-Path $ctx.Root 'body box.glb')) -eq $bodyHash -and
        $cg.source_files[0].sha256 -eq $curvesHash -and $cg.body_source_files[0].sha256 -eq $bodyHash) 'curves and body sources byte-identical'
    Check ((@($cg.files) -join ',') -eq 'Hair_BaseColorAlpha.png,hair_cards.glb') 'cards_glb report lists its files'
    Check ($cg.summary.cards -eq 6 -and $cg.summary.triangles -eq 72 -and $cg.summary.total_crossings -eq 0 -and
        @($cg.summary.bleeding_slots).Count -eq 0) 'six clean cards on a clean atlas'
    Check ($cg.summary.rig_ready -and @($cg.summary.empty_alpha_cards).Count -eq 0 -and @($cg.summary.padding_alpha_cards).Count -eq 0 -and
        @($cg.card_alpha.cards).Count -eq 6 -and $cg.card_alpha.opaque_threshold -eq 0.4) 'every card samples visible strands inside its slot'
    foreach ($a in $cg.card_alpha.cards) { Check ($a.texels -gt 0 -and $a.mean_opacity -gt 0.05 -and $a.padding_texels -eq 0) "card $($a.card) alpha coverage" }
    Check ($cg.delivery_contract.format -eq 'cards_glb' -and $cg.delivery_contract.engine_import_verified -eq $false) 'cards_glb names its delivery contract'
    $cgPng = Join-Path $cgDir 'Hair_BaseColorAlpha.png'
    $header = Png-Header $cgPng
    Check ($null -ne $header -and $header.Width -eq 256 -and $header.Height -eq 128 -and $header.Depth -eq 8 -and $header.Colour -eq 6) 'atlas PNG is 8-bit RGBA'
    Check (@($cg.bindings).Count -eq 1 -and $cg.bindings[0].role -eq 'base_color' -and $cg.image.sha256 -eq (Hash $cgPng) -and
        $cg.bindings[0].sha256 -eq $cg.image.sha256) 'embedded base colour hash equals the written PNG'
    $g = Glb-Json (Join-Path $cgDir 'hair_cards.glb')
    $mat = $g.materials[0]
    Check (@($g.materials).Count -eq 1 -and $mat.name -eq 'hair' -and $mat.alphaMode -eq 'MASK' -and [Math]::Abs($mat.alphaCutoff - 0.4) -lt 1e-6 -and
        $mat.doubleSided -eq $true -and $mat.pbrMetallicRoughness.baseColorTexture.index -eq 0) 'MASK 0.4 double-sided hair material with the atlas'
    $attributes = $g.meshes[0].primitives[0].attributes
    Check ($attributes.ContainsKey('TEXCOORD_0') -and $attributes.ContainsKey('NORMAL') -and $attributes.ContainsKey('TANGENT') -and
        @($g.images).Count -eq 1 -and $g.images[0].mimeType -eq 'image/png') 'cards carry UVs, normals and tangents; one embedded PNG'
    $cgAgain = Join-Path $work 'cards-glb-again'
    Check ((Run-Cli (@('op', 'hair.cards_glb', '--output-dir', $cgAgain) + $cgFlags + $cgSources)) -eq 0) 'hair.cards_glb repeat'
    foreach ($name in @('Hair_BaseColorAlpha.png', 'hair_cards.glb')) {
        Check ((Hash (Join-Path $cgDir $name)) -eq (Hash (Join-Path $cgAgain $name))) "same seeds same bytes: $name"
    }
    # The forelock strands name slot 1; a one-slot atlas lacks it, so the delivery is refused and writes nothing.
    $noSlot = Start-Owned (@('op', 'hair.cards_glb', '--output-dir', (Join-Path $work 'no-slot'), '--width', '256', '--height', '128',
        '--slots', '1', '--padding', '8', '--strands-per-slot', '12', '--seed', '7') + $cgSources)
    Check ($noSlot.Process.WaitForExit(30000) -and $noSlot.Process.ExitCode -notin @(0, 2)) 'strand on a missing atlas slot refused'
    Check (-not (Test-Path -LiteralPath (Join-Path $work 'no-slot'))) 'refused delivery writes nothing'

    # hair.motion: one bone carries the whole box (rig.weights), a 30 degree turn moves body and cards rigidly, so every
    # root stays on the posed support without slipping; a floating root stays detached; another mesh's weights are refused.
    [IO.File]::WriteAllText((Join-Path $ctx.Root 'skeleton.json'), ([ordered]@{ schema = 'uzasset.skeleton/1'; units = 'm'; bones = @(
        [ordered]@{ name = 'root'; parent = -1; head = @(0, -0.5, 0); tail = @(0, 0.5, 0);
            bind = @(1, 0, 0, 0, 0, 1, 0, -0.5, 0, 0, 1, 0, 0, 0, 0, 1); deform = $true }) } | ConvertTo-Json -Depth 20), [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText((Join-Path $ctx.Root 'poses.json'), ([ordered]@{ schema = 'uzasset.rom/1'; archetype = 'box'; required = @('rest', 'turn')
        poses = @(@{ name = 'rest'; rotations = @() }, @{ name = 'turn'; rotations = @(@{ bone = 'root'; space = 'local'; euler_xyz_deg = @(30, 0, 0) }) }) } |
        ConvertTo-Json -Depth 20), [Text.UTF8Encoding]::new($false))
    $weightsDir = Join-Path $work 'body-weights'
    Check ((Run-Cli @('op', 'rig.weights', '--output-dir', $weightsDir, '--source', "mesh=$(Join-Path $ctx.Root 'body box.glb')",
        '--source', "skeleton=$(Join-Path $ctx.Root 'skeleton.json')", '--seed-radius', '1.0')) -eq 0) 'rig.weights on the body box passes'
    Copy-Item -LiteralPath (Join-Path $weightsDir 'weights.json') -Destination (Join-Path $ctx.Root 'weights.json')
    $skeletonHash = Hash (Join-Path $ctx.Root 'skeleton.json')
    $weightsHash = Hash (Join-Path $ctx.Root 'weights.json')
    $posesHash = Hash (Join-Path $ctx.Root 'poses.json')
    $rigSources = @('--source', "body=$(Join-Path $ctx.Root 'body box.glb')", '--source', "skeleton=$(Join-Path $ctx.Root 'skeleton.json')",
        '--source', "weights=$(Join-Path $ctx.Root 'weights.json')", '--source', "poses=$(Join-Path $ctx.Root 'poses.json')")
    $motionDir = Join-Path $work 'motion'
    Check ((Run-Cli (@('op', 'hair.motion', '--output-dir', $motionDir, '--seed', '3', '--segments', '6', '--source',
        "curves=$(Join-Path $ctx.Root 'curves.json')") + $rigSources)) -eq 0) 'hair.motion with a rigid turn passes'
    $motion = Read-Json (Join-Path $motionDir 'report.json')
    $motionDoc = Read-Json (Join-Path $motionDir 'hair_motion.json')
    Check ($motion.summary.rig_ready -and $motion.summary.poses -eq 2 -and $motion.summary.slipped_card_poses -eq 0 -and
        $motion.summary.detached_card_poses -eq 0 -and $motion.summary.derived_weights) 'every root follows the turn: none slipped or detached'
    $turn = @($motion.poses | Where-Object { $_.name -eq 'turn' })[0]
    Check ($turn.max_posed_offset_m -le 1e-9 -and $turn.max_posed_root_distance_m -le 1e-9) 'posed roots stay on their posed attachment point'
    Check ($motionDoc.schema -eq 'uzasset.hair_motion/1' -and (@($motion.files) -join ',') -eq 'hair_motion.json') 'hair_motion.json written and listed'
    Check ((Hash (Join-Path $ctx.Root 'weights.json')) -eq $weightsHash -and (Hash (Join-Path $ctx.Root 'body box.glb')) -eq $bodyHash) 'motion sources byte-identical'
    $floatMotionDir = Join-Path $work 'motion-floating'
    Check ((Run-Cli (@('op', 'hair.motion', '--output-dir', $floatMotionDir, '--source', "curves=$(Join-Path $ctx.Root 'floating.json')") + $rigSources)) -eq 2) 'floating root in motion exits 2'
    $floatMotion = Read-Json (Join-Path $floatMotionDir 'report.json')
    Check (-not $floatMotion.summary.rig_ready -and $floatMotion.summary.detached_at_rest -eq 1) 'floating root detached at rest blocks rig-ready in motion'
    $null = Write-Box (Join-Path $ctx.Root 'other box.glb') 0.6
    $foreign = Start-Owned (@('op', 'hair.motion', '--output-dir', (Join-Path $work 'motion-foreign'), '--source', "curves=$(Join-Path $ctx.Root 'curves.json')",
        '--source', "body=$(Join-Path $ctx.Root 'other box.glb')", '--source', "skeleton=$(Join-Path $ctx.Root 'skeleton.json')",
        '--source', "weights=$(Join-Path $ctx.Root 'weights.json')", '--source', "poses=$(Join-Path $ctx.Root 'poses.json')"))
    Check ($foreign.Process.WaitForExit(30000) -and $foreign.Process.ExitCode -notin @(0, 2) -and $foreign.Err.Result -match 'another mesh') 'weights of another body refused'
    Check (-not (Test-Path -LiteralPath (Join-Path $work 'motion-foreign'))) 'refused motion writes nothing'

    # hair.cards_skinned_glb: the same cards skinned to the box's bone; the file carries a skin and JOINTS_0/WEIGHTS_0.
    $skinnedDir = Join-Path $work 'cards-skinned'
    Check ((Run-Cli (@('op', 'hair.cards_skinned_glb', '--output-dir', $skinnedDir) + $cgFlags + @('--source',
        "curves=$(Join-Path $ctx.Root 'curves.json')") + $rigSources)) -eq 0) 'hair.cards_skinned_glb passes'
    $skinned = Read-Json (Join-Path $skinnedDir 'report.json')
    Check ($skinned.summary.rig_ready_at_rest -and $skinned.summary.rig_ready_in_motion -and $skinned.summary.joints -eq 1 -and
        $skinned.summary.poses -eq 2 -and $skinned.verification.skin_round_trip -and $skinned.verification.materials_ok -and
        $skinned.verification.image_bound -and $skinned.sources_preserved) 'skinned cards verified at rest, in motion and by reimport'
    Check ((@($skinned.files) -join ',') -eq 'Hair_BaseColorAlpha.png,hair_motion.json,SKM_Hair.glb') 'skinned delivery lists its files'
    $glbBytes = [IO.File]::ReadAllBytes((Join-Path $skinnedDir 'SKM_Hair.glb'))
    $jsonLength = [BitConverter]::ToUInt32($glbBytes, 12)
    $gltf = [Text.Encoding]::UTF8.GetString($glbBytes, 20, $jsonLength) | ConvertFrom-Json -AsHashtable -Depth 64
    $attributes = $gltf.meshes[0].primitives[0].attributes
    Check (@($gltf.skins).Count -eq 1 -and @($gltf.skins[0].joints).Count -eq 1 -and $attributes.ContainsKey('JOINTS_0') -and
        $attributes.ContainsKey('WEIGHTS_0') -and $gltf.materials[0].alphaMode -eq 'MASK' -and $gltf.materials[0].doubleSided) 'GLB has one skin, joint influences and the MASK double-sided material'
    Check ((Hash (Join-Path $skinnedDir 'Hair_BaseColorAlpha.png')) -eq (Hash (Join-Path $cgDir 'Hair_BaseColorAlpha.png'))) 'skinned and static deliveries share the same atlas bytes'
    $floatSkinned = Join-Path $work 'cards-skinned-floating'
    Check ((Run-Cli (@('op', 'hair.cards_skinned_glb', '--output-dir', $floatSkinned) + $cgFlags + @('--source',
        "curves=$(Join-Path $ctx.Root 'floating.json')") + $rigSources)) -eq 2) 'a floating root fails the skinned delivery (exit 2)'

    # Rejections: missing output directory, missing source, out-of-range parameter.
    Check ((Start-Owned @('op', 'hair.atlas')).Process.WaitForExit(10000)) 'atlas without output dir ends'
    Check ($ctx.Processes[-1].Process.ExitCode -notin @(0, 2)) 'atlas without --output-dir is rejected'
    $missing = Start-Owned @('op', 'hair.cards', '--output-dir', (Join-Path $work 'nope'), '--source', "curves=$(Join-Path $ctx.Root 'curves.json')")
    Check ($missing.Process.WaitForExit(10000) -and $missing.Process.ExitCode -notin @(0, 2)) 'cards without body and slots rejected'
    $range = Start-Owned @('op', 'hair.atlas', '--output-dir', (Join-Path $work 'range'), '--slots', '0')
    Check ($range.Process.WaitForExit(10000) -and $range.Process.ExitCode -notin @(0, 2)) 'zero slots rejected'
    Check (-not (Test-Path -LiteralPath (Join-Path $work 'nope')) -and -not (Test-Path -LiteralPath (Join-Path $work 'range'))) 'rejections write nothing'

    # Job service: the same operations, equal reports and output bytes.
    $server = Start-Service
    $names = @((Request GET '/v1/operations').Json.operations | ForEach-Object { $_.name })
    foreach ($name in @('hair.contracts', 'hair.atlas', 'hair.cards', 'hair.lod', 'hair.cards_glb', 'hair.motion', 'hair.cards_skinned_glb')) { Check ($names -contains $name) "registry lists $name" }
    $atlasOptions = @{ width = 256; height = 128; slots = 4; columns = 2; padding_px = 8; strands_per_slot = 12; seed = 7 }
    $curveRef = @{ input = 'curves.json'; source_sha256 = $curvesHash }
    $jobs = @(
        @{ Body = (Job-Body 'hair.contracts' 'job-contracts' @{} @{}); Dir = $contractsDir },
        @{ Body = (Job-Body 'hair.atlas' 'job-atlas' $atlasOptions @{}); Dir = $atlasA },
        @{ Body = (Job-Body 'hair.cards' 'job-cards' @{ seed = 3; segments = 6 } @{ curves = $curveRef;
            body = @{ input = 'body box.glb'; source_sha256 = $bodyHash }; slots = @{ input = 'slots.json'; source_sha256 = $slotsHash } }); Dir = $cardsDir },
        @{ Body = (Job-Body 'hair.lod' 'job-lod' @{ card_ratio = 0.5 } @{ curves = $curveRef }); Dir = $lodDir },
        @{ Body = (Job-Body 'hair.cards_glb' 'job-cards-glb' ($atlasOptions + @{ card_seed = 3; segments = 6; alpha_cutoff = 0.4 }) @{
            curves = $curveRef; body = @{ input = 'body box.glb'; source_sha256 = $bodyHash } }); Dir = $cgDir },
        @{ Body = (Job-Body 'hair.motion' 'job-motion' @{ seed = 3; segments = 6 } @{ curves = $curveRef;
            body = @{ input = 'body box.glb'; source_sha256 = $bodyHash }; skeleton = @{ input = 'skeleton.json'; source_sha256 = $skeletonHash }
            weights = @{ input = 'weights.json'; source_sha256 = $weightsHash }; poses = @{ input = 'poses.json'; source_sha256 = $posesHash } }); Dir = $motionDir },
        @{ Body = (Job-Body 'hair.cards_skinned_glb' 'job-cards-skinned' ($atlasOptions + @{ card_seed = 3; segments = 6; alpha_cutoff = 0.4 }) @{
            curves = $curveRef; body = @{ input = 'body box.glb'; source_sha256 = $bodyHash }; skeleton = @{ input = 'skeleton.json'; source_sha256 = $skeletonHash }
            weights = @{ input = 'weights.json'; source_sha256 = $weightsHash }; poses = @{ input = 'poses.json'; source_sha256 = $posesHash } }); Dir = $skinnedDir })
    foreach ($job in $jobs) {
        $operation = $job.Body.operation
        $accepted = Request POST '/v1/jobs' $job.Body
        Check ($accepted.Status -eq 202) "$operation job accepted ($($accepted.Text))"
        $done = Wait-Job $accepted.Json.id
        Check ($done.state -eq 'succeeded') "$operation job succeeds"
        $jobReport = (Request GET "/v1/jobs/$($accepted.Json.id)/report").Json
        Check ((Comparable $jobReport) -ceq (Comparable (Read-Json (Join-Path $job.Dir 'report.json')))) "$operation CLI and job reports are equal"
        $published = @($done.outputs)
        Check ($published.Count -eq @($jobReport.files).Count) "$operation receipt lists every output"
        foreach ($output in $published) {
            Check ($output.sha256 -eq (Hash (Join-Path $job.Dir $output.name))) "$operation job and CLI $($output.name) bytes are equal"
        }
    }
    Write-Output "Hair operation checks passed: $($ctx.Count)"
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
