param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [string]$Report = '')
# phase28 1.3 security corpus. Every case names its expected refusal and fails unless that refusal is observed:
#   - malformed GLB/glTF through the CLI importer: truncated or oversized chunks, huge counts, out-of-range accessors,
#     buffer views and indices, cyclic/self/deep node graphs, deep JSON nesting, and external buffer URIs that
#     traverse, are absolute, UNC, device names or alternate data streams. Expected: exit 1 with a message, no report
#     published, no crash exit code (NTSTATUS), within 30 s;
#   - malicious job input paths through the local jobs API (traversal, absolute, UNC, device, stream, long, trailing
#     dot/space, junction, job store) and malformed GLB jobs. Expected: 4xx refusal or a failed job, never a report;
#   - API authentication: missing, wrong, truncated, wrong-scheme bearer; Origin and Host checks; query strings; weak or
#     missing tokens at startup;
#   - DLL search order: System32 copies of bcrypt.dll and comctl32.dll (the imports that are not KnownDLLs) planted
#     beside a copy of the executable must not be mapped by the running process; DependentLoadFlags must be 0x800.
# Loopback only (127.0.0.1); every UNC/device path is refused before any file or network access. No window opens.

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$startedUtc = [DateTime]::UtcNow
$work = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot ('../out/test-work/security-' + [Guid]::NewGuid().ToString('N'))))
$system32 = [Environment]::GetFolderPath('System')
$result = [ordered]@{ schema = 'uzasset.security_corpus/1'; started_utc = $startedUtc.ToString('o'); exe = $Exe
    exe_sha256 = (Get-FileHash -LiteralPath $Exe -Algorithm SHA256).Hash.ToLowerInvariant(); cases = [Collections.Generic.List[object]]::new() }
$failures = 0
# Open findings: cases whose expected refusal is not yet implemented by the owning module. They are recorded with
# pass = false and finding = true, listed in the summary, and do not fail the run; fixing one makes it pass.
$knownFindings = @{}
$processes = [Collections.Generic.List[object]]::new()

function Record([string]$Category, [string]$Name, [string]$Expected, [bool]$Pass, $Observed) {
    $finding = $knownFindings.ContainsKey("$Category.$Name")
    $result.cases.Add([ordered]@{ category = $Category; case = $Name; expected = $Expected; pass = $Pass; observed = $Observed
        finding = $(if ($finding) { $knownFindings["$Category.$Name"] } else { $null }) })
    if ($Pass) { return }
    if ($finding) { Write-Host "OPEN FINDING: $Category.$Name $($knownFindings["$Category.$Name"])"; return }
    $script:failures++; Write-Host "FAIL: $Category.$Name expected $Expected observed $($Observed | ConvertTo-Json -Depth 6 -Compress)"
}

function Run([string]$File, [string[]]$Arguments, [hashtable]$Environment = @{}, [int]$TimeoutSeconds = 30) {
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $File
    $info.WorkingDirectory = $work
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    foreach ($arg in $Arguments) { $info.ArgumentList.Add($arg) }
    $null = $info.Environment.Remove('UZASSET_TOKEN')
    foreach ($key in $Environment.Keys) { $info.Environment[$key] = $Environment[$key] }
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $process = [Diagnostics.Process]::Start($info)
    $out = $process.StandardOutput.ReadToEndAsync(); $err = $process.StandardError.ReadToEndAsync()
    $finished = $process.WaitForExit($TimeoutSeconds * 1000)
    if (-not $finished) { $process.Kill($true); $null = $process.WaitForExit(5000) }
    $process.WaitForExit()
    $record = @{ Exit = $(if ($finished) { $process.ExitCode } else { 'timeout' }); Ms = [Math]::Round($timer.Elapsed.TotalMilliseconds, 1)
        Out = $out.GetAwaiter().GetResult(); Err = $err.GetAwaiter().GetResult().Trim() }
    $process.Dispose()
    return $record
}

# ---------------------------------------------------------------- GLB construction
function New-GlbBytes([hashtable]$Doc, [byte[]]$Bin, [string]$JsonText = $null) {
    if (-not $JsonText) { $JsonText = $Doc | ConvertTo-Json -Depth 100 -Compress }
    $json = [Text.Encoding]::UTF8.GetBytes($JsonText)
    $jsonSize = [int]([Math]::Ceiling($json.Length / 4.0) * 4)
    $binSize = [int]([Math]::Ceiling($Bin.Length / 4.0) * 4)
    $memory = [IO.MemoryStream]::new()
    $w = [IO.BinaryWriter]::new($memory)
    foreach ($value in [uint32[]]@(0x46546C67, 2, (28 + $jsonSize + $binSize), $jsonSize, 0x4E4F534A)) { $w.Write($value) }
    $w.Write($json); for ($i = $json.Length; $i -lt $jsonSize; $i++) { $w.Write([byte]32) }
    $w.Write([uint32]$binSize); $w.Write([uint32]0x004E4942); $w.Write($Bin); for ($i = $Bin.Length; $i -lt $binSize; $i++) { $w.Write([byte]0) }
    $w.Flush(); $bytes = $memory.ToArray(); $w.Dispose(); $memory.Dispose()
    return , $bytes
}

function Base-Bin([uint16[]]$Indices = @(0, 1, 2)) {
    $memory = [IO.MemoryStream]::new(); $w = [IO.BinaryWriter]::new($memory)
    foreach ($v in [single[]]@(0, 0, 0, 1, 0, 0, 0, 1, 0)) { $w.Write($v) }
    foreach ($i in $Indices) { $w.Write($i) }
    $w.Write([uint16]0)
    $w.Flush(); $bytes = $memory.ToArray(); $w.Dispose(); $memory.Dispose()
    return , $bytes
}

function Base-Doc {
    return @{ asset = @{ version = '2.0' }; scene = 0; scenes = @(@{ nodes = @(0) }); nodes = @(@{ mesh = 0 })
        meshes = @(@{ primitives = @(@{ attributes = @{ POSITION = 0 }; indices = 1; mode = 4 }) })
        buffers = @(@{ byteLength = 44 })
        bufferViews = @(@{ buffer = 0; byteOffset = 0; byteLength = 36 }, @{ buffer = 0; byteOffset = 36; byteLength = 6 })
        accessors = @(@{ bufferView = 0; componentType = 5126; count = 3; type = 'VEC3'; min = @(0, 0, 0); max = @(1, 1, 0) },
            @{ bufferView = 1; componentType = 5123; count = 3; type = 'SCALAR' }) }
}

function Set-UInt32([byte[]]$Bytes, [int]$Offset, [uint32]$Value) {
    [BitConverter]::GetBytes($Value).CopyTo($Bytes, $Offset)
    return , $Bytes
}

try {
    [IO.Directory]::CreateDirectory($work) | Out-Null
    $corpus = Join-Path $work 'corpus'
    [IO.Directory]::CreateDirectory($corpus) | Out-Null
    $valid = New-GlbBytes (Base-Doc) (Base-Bin)

    # ---- Control: the valid base imports (exit 0 or 2), so every refusal below is caused by its defect ----
    [IO.File]::WriteAllBytes((Join-Path $corpus 'valid.glb'), $valid)
    $control = Run $Exe @('inspect', (Join-Path $corpus 'valid.glb'), '--output', (Join-Path $work 'valid-report.json'))
    Record 'control' 'valid_glb_imports' 'exit 0 or 2 with a report' ($control.Exit -in @(0, 2) -and (Test-Path -LiteralPath (Join-Path $work 'valid-report.json'))) @{ exit = $control.Exit; stderr = $control.Err }

    # ---- Malformed GLB corpus ----
    $cases = [ordered]@{}
    $cases['empty_file'] = [byte[]]@()
    $cases['header_only'] = [byte[]]$valid[0..11]
    $bad = [byte[]]$valid.Clone(); $bad[0] = 0x00; $cases['bad_magic'] = $bad
    $cases['declared_length_exceeds_file'] = Set-UInt32 ([byte[]]$valid.Clone()) 8 ([uint32]($valid.Length + 4096))
    $cases['json_chunk_length_overflow'] = Set-UInt32 ([byte[]]$valid.Clone()) 12 ([uint32]0x7FFFFFF0)
    $cut = [byte[]]$valid[0..($valid.Length - 9)]
    $cases['truncated_bin_chunk'] = Set-UInt32 $cut 8 ([uint32]$cut.Length)
    $cases['invalid_json'] = New-GlbBytes $null (Base-Bin) '{"asset":{"version":"2.0"},"nodes":[{'
    $doc = Base-Doc; $doc.accessors[0].count = 2147483647; $cases['accessor_count_huge'] = New-GlbBytes $doc (Base-Bin)
    $doc = Base-Doc; $doc.accessors[0].byteOffset = 1000; $cases['accessor_offset_out_of_range'] = New-GlbBytes $doc (Base-Bin)
    $doc = Base-Doc; $doc.bufferViews[0].byteLength = 100000; $cases['buffer_view_out_of_range'] = New-GlbBytes $doc (Base-Bin)
    $cases['index_out_of_range'] = New-GlbBytes (Base-Doc) (Base-Bin @(0, 1, 60000))
    $doc = Base-Doc; $doc.accessors[1].bufferView = 7; $cases['accessor_buffer_view_index_out_of_range'] = New-GlbBytes $doc (Base-Bin)
    $doc = Base-Doc; $doc.nodes[0].mesh = 5; $cases['node_mesh_index_out_of_range'] = New-GlbBytes $doc (Base-Bin)
    $doc = Base-Doc; $doc.nodes = @(@{ mesh = 0; children = @(1) }, @{ children = @(0) }); $cases['node_cycle'] = New-GlbBytes $doc (Base-Bin)
    $doc = Base-Doc; $doc.nodes = @(@{ mesh = 0; children = @(0) }); $cases['node_self_child'] = New-GlbBytes $doc (Base-Bin)
    $doc = Base-Doc
    $doc.nodes = @(for ($i = 0; $i -lt 2000; $i++) { if ($i -lt 1999) { @{ children = @($i + 1) } } else { @{ mesh = 0 } } })
    $cases['node_chain_depth_2000'] = New-GlbBytes $doc (Base-Bin)
    $doc = Base-Doc; $doc.buffers[0].byteLength = 1099511627776; $cases['buffer_declared_1_tib'] = New-GlbBytes $doc (Base-Bin)
    $deep = (Base-Doc | ConvertTo-Json -Depth 100 -Compress)
    $deep = $deep.Substring(0, $deep.Length - 1) + ',"extras":' + ('[' * 100000) + (']' * 100000) + '}'
    $cases['json_nesting_100000'] = New-GlbBytes $null (Base-Bin) $deep
    $doc = Base-Doc; $doc.extensionsRequired = @('KHR_unknown_extension'); $doc.extensionsUsed = @('KHR_unknown_extension')
    $cases['required_extension_unknown'] = New-GlbBytes $doc (Base-Bin)
    foreach ($name in $cases.Keys) {
        $file = Join-Path $corpus "$name.glb"
        [IO.File]::WriteAllBytes($file, [byte[]]$cases[$name])
        $out = Join-Path $work "report-$name.json"
        $run = Run $Exe @('inspect', $file, '--output', $out)
        $pass = $run.Exit -eq 1 -and $run.Err.Length -gt 0 -and -not (Test-Path -LiteralPath $out)
        Record 'malformed_glb' $name 'exit 1, message, no report' $pass @{ exit = $run.Exit; ms = $run.Ms; stderr = $run.Err }
    }

    # ---- External buffer URIs in a .gltf (no file or network access may follow) ----
    $outside = Join-Path $work 'outside.bin'
    [IO.File]::WriteAllBytes($outside, (Base-Bin))
    $gltfDir = Join-Path $corpus 'gltf'
    [IO.Directory]::CreateDirectory($gltfDir) | Out-Null
    $uris = [ordered]@{ traversal = '../../outside.bin'; percent_traversal = '%2E%2E/%2E%2E/outside.bin'; absolute_drive = 'C:/Windows/win.ini'
        absolute_root = '/Windows/win.ini'; unc = '//uzasset-unreachable.invalid/share/x.bin'; backslash_unc = '\\uzasset-unreachable.invalid\share\x.bin'
        device_nul = 'NUL'; device_con = 'CON'; alternate_stream = 'x.bin:stream'; query = 'x.bin?a=1'; nul_escape = 'x%00.bin'
        unsupported_scheme = 'http://127.0.0.1:9/x.bin' }
    foreach ($name in $uris.Keys) {
        $doc = Base-Doc; $doc.buffers[0].uri = $uris[$name]
        $file = Join-Path $gltfDir "$name.gltf"
        [IO.File]::WriteAllText($file, ($doc | ConvertTo-Json -Depth 20 -Compress), [Text.UTF8Encoding]::new($false))
        $out = Join-Path $work "report-uri-$name.json"
        $run = Run $Exe @('inspect', $file, '--output', $out)
        $pass = $run.Exit -eq 1 -and $run.Err.Length -gt 0 -and -not (Test-Path -LiteralPath $out)
        Record 'buffer_uri' $name 'exit 1, message, no report' $pass @{ uri = $uris[$name]; exit = $run.Exit; ms = $run.Ms; stderr = $run.Err }
    }

    # ---- CLI output: never overwrite ----
    $existing = Join-Path $work 'existing.json'
    [IO.File]::WriteAllText($existing, 'keep')
    $run = Run $Exe @('inspect', (Join-Path $corpus 'valid.glb'), '--output', $existing)
    Record 'cli_output' 'existing_output_not_overwritten' 'exit 1, file unchanged' ($run.Exit -eq 1 -and [IO.File]::ReadAllText($existing) -eq 'keep') @{ exit = $run.Exit; stderr = $run.Err }

    # ---- Startup token policy ----
    $root = Join-Path $work 'root'
    $store = Join-Path $root 'store'
    [IO.Directory]::CreateDirectory($store) | Out-Null
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0); $listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
    $serveArgs = @('serve', '--root', $root, '--store', $store, '--port', "$port")
    foreach ($case in @(@{ n = 'token_missing'; e = @{} }, @{ n = 'token_31_chars'; e = @{ UZASSET_TOKEN = ('a' * 31) } },
            @{ n = 'token_with_space'; e = @{ UZASSET_TOKEN = ('a' * 20 + ' ' + 'b' * 20) } })) {
        $run = Run $Exe $serveArgs $case.e 15
        Record 'api_startup' $case.n 'exit 1 before listening' ($run.Exit -eq 1) @{ exit = $run.Exit; stderr = $run.Err }
    }

    # ---- Jobs API ----
    $token = [Convert]::ToHexString([Security.Cryptography.RandomNumberGenerator]::GetBytes(32))
    $info = [Diagnostics.ProcessStartInfo]::new($Exe)
    foreach ($arg in $serveArgs) { $info.ArgumentList.Add($arg) }
    $info.UseShellExecute = $false; $info.CreateNoWindow = $true; $info.RedirectStandardOutput = $true; $info.RedirectStandardError = $true
    $info.Environment['UZASSET_TOKEN'] = $token
    $server = [Diagnostics.Process]::Start($info)
    $processes.Add($server)
    $null = $server.StandardOutput.ReadToEndAsync(); $null = $server.StandardError.ReadToEndAsync()
    $client = [Net.Http.HttpClient]::new(); $client.Timeout = [TimeSpan]::FromSeconds(10)
    $client.DefaultRequestHeaders.ConnectionClose = $true   # a new connection per request: the server closes an idle one after 2 s, which can drop a POST sent at that moment
    function Send([string]$Method, [string]$Path, $Body = $null, [string]$Authorization = "Bearer $token", [hashtable]$Headers = @{}) {
        $message = [Net.Http.HttpRequestMessage]::new([Net.Http.HttpMethod]::new($Method), "http://127.0.0.1:$port$Path")
        try {
            if ($Authorization) { $null = $message.Headers.TryAddWithoutValidation('Authorization', $Authorization) }
            foreach ($key in $Headers.Keys) { if ($key -eq 'Host') { $message.Headers.Host = $Headers[$key] } else { $null = $message.Headers.TryAddWithoutValidation($key, $Headers[$key]) } }
            if ($null -ne $Body) { $message.Content = [Net.Http.StringContent]::new(($Body | ConvertTo-Json -Depth 20 -Compress), [Text.Encoding]::UTF8, 'application/json') }
            $response = $client.SendAsync($message).GetAwaiter().GetResult()
            try {
                $text = $response.Content.ReadAsStringAsync().GetAwaiter().GetResult()
                $json = $null; try { $json = $text | ConvertFrom-Json } catch { }
                $code = $null
                if ($null -ne $json -and $json -isnot [array] -and $json.PSObject.Properties.Name -contains 'error') {
                    $code = if ($json.error -is [string]) { $json.error } else { $json.error.code } }
                return @{ Status = [int]$response.StatusCode; Code = $code; Json = $json; Text = $text; Leaks = $text.Contains($token)
                    WwwAuthenticate = [bool]$response.Headers.WwwAuthenticate.Count }
            } finally { $response.Dispose() }
        } finally { $message.Dispose() }
    }
    $timer = [Diagnostics.Stopwatch]::StartNew(); $ready = $false
    while (-not $ready -and $timer.Elapsed.TotalSeconds -lt 15) {
        if ($server.HasExited) { throw "serve exited with $($server.ExitCode)" }
        try { $ready = (Send GET '/health').Status -eq 200 } catch { Start-Sleep -Milliseconds 50 }
    }
    if (-not $ready) { throw 'serve did not become ready' }

    $wrong = -join ($token.ToCharArray() | ForEach-Object { if ($_ -eq 'A') { 'B' } else { 'A' } })
    $auth = [ordered]@{
        missing_authorization = @{ a = ''; status = 401 }; wrong_token_same_length = @{ a = "Bearer $wrong"; status = 401 }
        truncated_token = @{ a = "Bearer $($token.Substring(0, $token.Length - 1))"; status = 401 }; token_with_suffix = @{ a = "Bearer ${token}0"; status = 401 }
        basic_scheme = @{ a = "Basic $token"; status = 401 }; lowercase_scheme = @{ a = "bearer $token"; status = 401 }; bare_token = @{ a = $token; status = 401 }
        origin_header = @{ a = "Bearer $token"; h = @{ Origin = 'http://evil.example' }; status = 403 }
        foreign_host = @{ a = "Bearer $token"; h = @{ Host = "evil.example:$port" }; status = 403 }
    }
    foreach ($name in $auth.Keys) {
        $case = $auth[$name]
        foreach ($route in @(@('GET', '/health'), @('GET', '/v1/jobs'), @('POST', '/v1/jobs'))) {
            $body = if ($route[0] -eq 'POST') { @{ schema_version = 1 } } else { $null }
            $headers = if ($case.ContainsKey('h')) { $case.h } else { @{} }
            $response = Send $route[0] $route[1] $body $case.a $headers
            $pass = $response.Status -eq $case.status -and -not $response.Leaks -and ($case.status -ne 401 -or $response.WwwAuthenticate)
            Record 'api_auth' "$name.$($route[0])$($route[1] -replace '/', '_')" "HTTP $($case.status), token not echoed" $pass @{ status = $response.Status; code = $response.Code }
        }
    }
    $response = Send GET '/health?x=1'
    Record 'api_auth' 'query_string' 'HTTP 400 query_parameters_not_supported' ($response.Status -eq 400) @{ status = $response.Status; code = $response.Code }
    $response = Send GET '/health'
    Record 'api_auth' 'valid_token_control' 'HTTP 200' ($response.Status -eq 200) @{ status = $response.Status }

    # Malicious input paths: each is refused before a job exists.
    $outsideDir = Join-Path $work 'fora'
    [IO.Directory]::CreateDirectory($outsideDir) | Out-Null
    [IO.File]::WriteAllBytes((Join-Path $outsideDir 'outside.glb'), $valid)
    [IO.File]::WriteAllBytes((Join-Path $store 'in-store.glb'), $valid)
    $null = New-Item -ItemType Junction -Path (Join-Path $root 'ligacao') -Target $outsideDir
    $validHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($valid)).ToLowerInvariant()
    $paths = [ordered]@{ traversal = '../fora/outside.glb'; nested_traversal = 'a/../../fora/outside.glb'; absolute_root = '/fora/outside.glb'
        absolute_drive = 'C:/Windows/outside.glb'; unc_forward = '//uzasset-unreachable.invalid/share/x.glb'
        unc_backslash = '\\uzasset-unreachable.invalid\share\x.glb'; win32_device_namespace = '\\.\PhysicalDrive0'
        win32_file_namespace = '\\?\C:\Windows\x.glb'; device_nul = 'NUL.glb'; device_con_dir = 'CON/x.glb'; alternate_stream = 'x.glb:evil'
        default_stream = 'x.glb::$DATA'; trailing_dot = 'x.glb.'; trailing_space = 'x.glb '; dot_segment = './x.glb'; empty = ''
        long_path_1100 = (('a' * 50 + '/') * 21) + 'x.glb'; wrong_kind = 'x.gltf'; junction_escape = 'ligacao/outside.glb'
        job_store = 'store/in-store.glb'; nul_character = "x`0.glb" }
    $index = 0
    foreach ($name in $paths.Keys) {
        $index++
        $body = @{ schema_version = 1; operation = 'asset.inspect'; operation_version = 1; input = $paths[$name]; source_sha256 = $validHash
            idempotency_key = "path-$index"; timeout_ms = 30000 }
        $response = Send POST '/v1/jobs' $body
        $pass = $response.Status -in @(400, 422) -and $response.Code -in @('invalid_input', 'invalid_request')
        Record 'api_path' $name 'HTTP 400/422 invalid_input' $pass @{ input = $paths[$name]; status = $response.Status; code = $response.Code }
    }
    $listed = Send GET '/v1/jobs'
    Record 'api_path' 'no_job_created' 'no job in the store after the refused paths' ($listed.Status -eq 200 -and $listed.Text.Trim() -eq '[]') @{ status = $listed.Status; body = $listed.Text }

    # Malformed GLB jobs: header defects are refused at submission; deeper defects fail in the worker without a report.
    foreach ($name in @('header_only', 'declared_length_exceeds_file', 'json_chunk_length_overflow', 'invalid_json')) {
        $bytes = [byte[]]$cases[$name]
        [IO.File]::WriteAllBytes((Join-Path $root "$name.glb"), $bytes)
        $hash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes)).ToLowerInvariant()
        $response = Send POST '/v1/jobs' @{ schema_version = 1; operation = 'asset.inspect'; operation_version = 1; input = "$name.glb"
            source_sha256 = $hash; idempotency_key = "glb-$name"; timeout_ms = 30000 }
        Record 'api_glb' $name 'HTTP 422 invalid_glb' ($response.Status -eq 422 -and $response.Code -eq 'invalid_glb') @{ status = $response.Status; code = $response.Code }
    }
    foreach ($name in @('accessor_count_huge', 'node_cycle', 'index_out_of_range', 'json_nesting_100000')) {
        $bytes = [byte[]]$cases[$name]
        [IO.File]::WriteAllBytes((Join-Path $root "$name.glb"), $bytes)
        $hash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes)).ToLowerInvariant()
        $response = Send POST '/v1/jobs' @{ schema_version = 1; operation = 'asset.inspect'; operation_version = 1; input = "$name.glb"
            source_sha256 = $hash; idempotency_key = "glb-$name"; timeout_ms = 30000 }
        $observed = @{ status = $response.Status; code = $response.Code }
        $pass = $false
        if ($response.Status -eq 422) { $pass = $response.Code -in @('invalid_glb', 'json_depth_limit') }
        elseif ($response.Status -eq 202) {
            $id = $response.Json.id
            $timer = [Diagnostics.Stopwatch]::StartNew(); $receipt = $null
            while ($timer.Elapsed.TotalSeconds -lt 60) {
                $receipt = (Send GET "/v1/jobs/$id").Json
                if ($receipt.state -in @('succeeded', 'failed', 'cancelled')) { break }
                Start-Sleep -Milliseconds 50
            }
            $reportStatus = (Send GET "/v1/jobs/$id/report").Status
            $observed.state = $receipt.state; $observed.error = $receipt.PSObject.Properties['error']?.Value; $observed.report_status = $reportStatus
            $pass = $receipt.state -eq 'failed' -and $reportStatus -ne 200
        }
        Record 'api_glb' $name 'HTTP 422, or an accepted job that ends failed without a report' $pass $observed
    }
    $server.Kill($true); $null = $server.WaitForExit(5000)

    # ---- DLL search order: System32 copies of the non-KnownDLL imports planted beside a copy of the executable ----
    # The serving process does not allow module enumeration by another process here, so a planted file counts as loaded
    # when it is mapped, which a write-exclusive open reveals; the running executable copy is the detector's control.
    $image = [IO.File]::ReadAllBytes($Exe)
    $plant = Join-Path $work 'plant'
    [IO.Directory]::CreateDirectory($plant) | Out-Null
    $copy = Join-Path $plant 'UzAsset3D.exe'
    [IO.File]::WriteAllBytes($copy, $image)
    $plantedDlls = @('bcrypt.dll', 'comctl32.dll')
    foreach ($dll in $plantedDlls) { Copy-Item -LiteralPath (Join-Path $system32 $dll) -Destination (Join-Path $plant $dll) }
    $probeRoot = Join-Path $plant 'root'; $probeStore = Join-Path $probeRoot 'store'
    [IO.Directory]::CreateDirectory($probeStore) | Out-Null
    $l = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0); $l.Start(); $probePort = $l.LocalEndpoint.Port; $l.Stop()
    $probe = [Diagnostics.ProcessStartInfo]::new($copy)
    foreach ($arg in @('serve', '--root', $probeRoot, '--store', $probeStore, '--port', "$probePort")) { $probe.ArgumentList.Add($arg) }
    $probe.UseShellExecute = $false; $probe.CreateNoWindow = $true; $probe.RedirectStandardOutput = $true; $probe.RedirectStandardError = $true
    $probe.WorkingDirectory = $plant
    $probe.Environment['UZASSET_TOKEN'] = $token
    $process = [Diagnostics.Process]::Start($probe)
    $processes.Add($process)
    $null = $process.StandardOutput.ReadToEndAsync(); $null = $process.StandardError.ReadToEndAsync()
    $loaded = $false; $t = [Diagnostics.Stopwatch]::StartNew()
    while ($t.Elapsed.TotalSeconds -lt 10 -and -not $process.HasExited -and -not $loaded) {
        $loaded = ((tasklist /m bcrypt.dll /fi "PID eq $($process.Id)" /fo csv /nh) -join '') -match '"bcrypt[.]dll"'
        if (-not $loaded) { $null = $process.WaitForExit(100) }
    }
    function Test-Mapped([string]$Path) { try { $s = [IO.File]::Open($Path, 'Open', 'ReadWrite', 'None'); $s.Dispose(); return $false } catch { return $true } }
    Record 'dll_search' 'probe_running' 'serving process alive with bcrypt.dll loaded' ($loaded -and -not $process.HasExited) @{ bcrypt_loaded = $loaded; exited = $process.HasExited }
    Record 'dll_search' 'detector_sees_running_image' 'the running executable copy is mapped' (Test-Mapped $copy)
    foreach ($dll in $plantedDlls) {
        $mapped = Test-Mapped (Join-Path $plant $dll)
        Record 'dll_search' "planted_$($dll -replace '[.]dll$', '')_not_mapped" 'planted copy beside the executable is not mapped' (-not $mapped) @{ mapped = $mapped }
    }
    if (-not $process.HasExited) { $process.Kill($true); $null = $process.WaitForExit(5000) }
    # Load configuration DependentLoadFlags (offset 78) restricts static imports to System32.
    $pe = [BitConverter]::ToInt32($image, 0x3C); $optional = $pe + 24
    $loadConfigRva = [BitConverter]::ToUInt32($image, $optional + 112 + 8 * 10)
    $sections = [BitConverter]::ToUInt16($image, $pe + 6); $table = $optional + [BitConverter]::ToUInt16($image, $pe + 20); $offset = -1
    for ($i = 0; $i -lt $sections; $i++) {
        $at = $table + 40 * $i; $va = [BitConverter]::ToUInt32($image, $at + 12); $size = [BitConverter]::ToUInt32($image, $at + 8)
        if ($loadConfigRva -ge $va -and $loadConfigRva -lt $va + $size) { $offset = [int]($loadConfigRva - $va + [BitConverter]::ToUInt32($image, $at + 20)) }
    }
    if ($offset -lt 0) { throw 'Load configuration directory not found' }
    $flags = [BitConverter]::ToUInt16($image, $offset + 78)
    Record 'dll_search' 'dependent_load_flags_system32' 'DependentLoadFlags = 0x800' ($flags -eq 0x800) @{ flags = ('0x{0:X}' -f $flags) }
} catch {
    $failures++
    $result.error = $_.Exception.Message
    $result.at = $_.InvocationInfo.PositionMessage
    Write-Host "ERROR: $($_.Exception.Message) $($_.InvocationInfo.PositionMessage)"
} finally {
    foreach ($process in $processes) { try { if (-not $process.HasExited) { $process.Kill($true); $null = $process.WaitForExit(5000) } } catch { } }
    $result.finished_utc = [DateTime]::UtcNow.ToString('o')
    $result.total = $result.cases.Count
    $result.failed = $failures
    $result.open_findings = @($result.cases | Where-Object { $null -ne $_.finding -and -not $_.pass } | ForEach-Object { "$($_.category).$($_.case)" })
    $result.passed = ($failures -eq 0)
    if (-not $Report) {
        $Report = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot ('../out/release-qualification/security-corpus-' + $startedUtc.ToString('yyyyMMddTHHmmssZ') + '.json')))
    }
    [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Report)) | Out-Null
    [IO.File]::WriteAllText($Report, ($result | ConvertTo-Json -Depth 12), [Text.UTF8Encoding]::new($false))
    $junction = Join-Path $work 'root/ligacao'
    if (Test-Path -LiteralPath $junction) { [IO.Directory]::Delete($junction) }
    if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
}
Write-Host "security corpus: $($result.cases.Count - $failures - @($result.open_findings).Count)/$($result.cases.Count) cases as expected, $(@($result.open_findings).Count) open finding(s), $failures failure(s); result $Report"
if ($failures) { exit 1 }
