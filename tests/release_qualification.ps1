param(
    [string]$CMake = '',
    [Parameter(Mandatory = $true)][string]$Build,
    [string]$Config = 'Release',
    [Parameter(Mandatory = $true)][string]$ReferencesFixture,
    [Parameter(Mandatory = $true)][string]$AssetsFixture,
    [Parameter(Mandatory = $true)][string]$FitFixture,
    [string]$Report = '',
    [string]$Package = '')
# phase28 release qualification (CTest label "release"). Builds nothing: installs the already built configuration to a
# fresh prefix under a path with spaces and non-ASCII characters, then checks
#   - the package holds exactly UzAsset3D.exe, UzAsset3D.sbom.json and the SHA-256 manifest UzAsset3D.sha256, which
#     matches the other two files; on Linux the executable has no extension, and the workbench window, a program of its
#     own, and its license are in the package and the manifest where they were built;
#   - the PE import and delay-import inventory of every shipped binary names only the allow-listed Windows system DLLs
#     (own PE parser), and dumpbin /dependents from the build machine's MSVC tools lists the same DLLs;
#   - DLL search-order hardening: static imports resolve from System32 only (load-config DependentLoadFlags 0x800) and
#     the executable imports SetDefaultDllDirectories;
#   - on Linux instead, from the ELF dynamic section (own parser, and readelf lists the same): only allow-listed system
#     libraries are needed, and no DT_RPATH or DT_RUNPATH adds a folder to their search;
#   - every pinned third-party file hashes to the SHA-256 in third_party/README.md, and every file there is listed;
#   - `--licenses` carries every README notice and the full text of every pinned license file;
#   - the packaged SBOM is CycloneDX 1.5 and equals the README components, licenses, sources and hashes;
#   - offline smoke: --help, --version, operations and one operation per registered namespace on generated fixtures,
#     each spawned with PATH = System32 only, or on Linux an empty folder (no Python/Node), with source hashes, peak
#     working set and wall time.
# Writes a machine-readable result (default <Build>/release-qualification/release-qualification-<UTC>.json).
# Not a clean-machine claim: it runs on the build machine with its installed runtimes present outside PATH.
# Clean-machine mode (phase28 1.2): -Package <folder with the three package files> copies that package into the test
# prefix instead of running cmake --install; -Build is then only a writable work folder, and the dumpbin cross-check,
# which needs the MSVC tools, is recorded as not run instead of failing.

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$toolbox = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$thirdParty = Join-Path $toolbox 'third_party'
$Build = [IO.Path]::GetFullPath($Build)
$startedUtc = [DateTime]::UtcNow
$work = Join-Path $Build ('test-work/' + [Guid]::NewGuid().ToString('N'))
$spaced = Join-Path $work 'teste ação'
$prefix = Join-Path $spaced 'pacote instalado'
$fixtures = Join-Path $spaced 'entradas'
$outputs = Join-Path $spaced 'saídas'
$system32 = $IsWindows ? [Environment]::GetFolderPath('System') : (Join-Path $work 'no programs')
$result = [ordered]@{ schema = 'uzasset.release_qualification/1'; started_utc = $startedUtc.ToString('o'); config = $Config
    machine = [Environment]::MachineName; os = [Environment]::OSVersion.VersionString; checks = [Collections.Generic.List[object]]::new() }
$failures = 0

if ($IsWindows) { Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class UzReleasePsapi {
    [StructLayout(LayoutKind.Sequential)]
    public struct Counters {
        public uint cb; public uint PageFaultCount; public UIntPtr PeakWorkingSetSize; public UIntPtr WorkingSetSize;
        public UIntPtr QuotaPeakPagedPoolUsage; public UIntPtr QuotaPagedPoolUsage; public UIntPtr QuotaPeakNonPagedPoolUsage;
        public UIntPtr QuotaNonPagedPoolUsage; public UIntPtr PagefileUsage; public UIntPtr PeakPagefileUsage;
    }
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool K32GetProcessMemoryInfo(IntPtr process, out Counters counters, uint size);
    public static long PeakWorkingSet(IntPtr process) {
        Counters c;
        if (!K32GetProcessMemoryInfo(process, out c, (uint)Marshal.SizeOf(typeof(Counters))))
            throw new System.ComponentModel.Win32Exception();
        return (long)c.PeakWorkingSetSize.ToUInt64();
    }
}
'@ }

# Linux keeps no counters of a process that ended: its peak resident size is read while it runs, every 2 ms. A run about
# as short can end before it is read, and has none.
function Wait-Exit([Diagnostics.Process]$Process, [int]$TimeoutSeconds) {
    if ($IsWindows) { return $Process.WaitForExit($TimeoutSeconds * 1000) }
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $script:sampledPeak = $null
    do {
        try { $Process.Refresh(); $peak = $Process.PeakWorkingSet64; if ($peak -gt 0) { $script:sampledPeak = $peak } } catch { }
        if ($Process.WaitForExit(2)) { return $true }
    } while ($timer.Elapsed.TotalSeconds -lt $TimeoutSeconds)
    return $false
}

function Check([string]$Name, [bool]$Pass, $Detail = $null) {
    $result.checks.Add([ordered]@{ check = $Name; pass = $Pass; detail = $Detail })
    if (-not $Pass) { $script:failures++; Write-Host "FAIL: $Name $(if ($null -ne $Detail) { $Detail | ConvertTo-Json -Depth 8 -Compress })" }
}

function Hash([string]$Path) { return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }
function Normalize([string]$Text) { return (($Text -replace "`r", '') -split "`n" | ForEach-Object { $_.TrimEnd() }) -join "`n" }
function Tree-Hashes([string]$Root) {
    $map = [ordered]@{}
    Get-ChildItem -LiteralPath $Root -Recurse -File | Sort-Object FullName | ForEach-Object {
        $map[[IO.Path]::GetRelativePath($Root, $_.FullName)] = Hash $_.FullName }
    return $map
}

# Runs a program with PATH reduced to System32 and Python/Node variables removed; records exit, wall time, peak WS.
function Invoke-Sanitized([string]$File, [string[]]$Arguments, [int]$TimeoutSeconds = 300) {
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $File
    $info.WorkingDirectory = $spaced
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.StandardOutputEncoding = [Text.UTF8Encoding]::new($false)
    $info.StandardErrorEncoding = [Text.UTF8Encoding]::new($false)
    foreach ($arg in $Arguments) { $info.ArgumentList.Add($arg) }
    foreach ($key in @($info.Environment.Keys)) {
        if ($key -match '^(PATH|PYTHON.*|NODE_.*|NPM_.*|VIRTUAL_ENV|CONDA_.*|LD_.*|UZASSET_TOKEN)$') { $null = $info.Environment.Remove($key) }
    }
    $info.Environment['PATH'] = $system32
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $process = [Diagnostics.Process]::Start($info)
    $handle = $process.SafeHandle
    $out = $process.StandardOutput.ReadToEndAsync()
    $err = $process.StandardError.ReadToEndAsync()
    if (-not (Wait-Exit $process $TimeoutSeconds)) {
        $process.Kill($true)
        throw "$([IO.Path]::GetFileName($File)) $($Arguments -join ' ') exceeded $TimeoutSeconds s"
    }
    $process.WaitForExit()
    $timer.Stop()
    $peak = $IsWindows ? [UzReleasePsapi]::PeakWorkingSet($handle.DangerousGetHandle()) : $sampledPeak
    $record = @{ Code = $process.ExitCode; Out = $out.GetAwaiter().GetResult(); Err = $err.GetAwaiter().GetResult()
        WallMs = [Math]::Round($timer.Elapsed.TotalMilliseconds, 1); PeakWorkingSetBytes = $peak }
    $process.Dispose()
    return $record
}

# Imported and delay-imported DLL names of a PE32+ image, read from its data directories.
function Get-PeImports([string]$Path) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    if ([BitConverter]::ToUInt16($bytes, 0) -ne 0x5A4D) { throw 'Not an MZ image' }
    $pe = [BitConverter]::ToInt32($bytes, 0x3C)
    if ([BitConverter]::ToUInt32($bytes, $pe) -ne 0x4550) { throw 'Missing PE signature' }
    $machine = [BitConverter]::ToUInt16($bytes, $pe + 4)
    $sectionCount = [BitConverter]::ToUInt16($bytes, $pe + 6)
    $optionalSize = [BitConverter]::ToUInt16($bytes, $pe + 20)
    $optional = $pe + 24
    if ([BitConverter]::ToUInt16($bytes, $optional) -ne 0x20B) { throw 'Not a PE32+ image' }
    $subsystem = [BitConverter]::ToUInt16($bytes, $optional + 68)
    $directoryCount = [BitConverter]::ToUInt32($bytes, $optional + 108)
    $sections = @()
    $table = $optional + $optionalSize
    for ($i = 0; $i -lt $sectionCount; $i++) {
        $at = $table + 40 * $i
        $sections += @{ Va = [BitConverter]::ToUInt32($bytes, $at + 12); Size = [Math]::Max([BitConverter]::ToUInt32($bytes, $at + 8),
            [BitConverter]::ToUInt32($bytes, $at + 16)); Raw = [BitConverter]::ToUInt32($bytes, $at + 20) }
    }
    $toOffset = {
        param([uint32]$Rva)
        foreach ($s in $sections) { if ($Rva -ge $s.Va -and $Rva -lt $s.Va + $s.Size) { return [int]($Rva - $s.Va + $s.Raw) } }
        throw "RVA 0x$('{0:X}' -f $Rva) outside every section"
    }
    $name = { param([uint32]$Rva) $o = & $toOffset $Rva; $e = $o; while ($bytes[$e] -ne 0) { $e++ }; [Text.Encoding]::ASCII.GetString($bytes, $o, $e - $o) }
    $directory = { param([int]$Index) if ($Index -ge $directoryCount) { return 0 }; [BitConverter]::ToUInt32($bytes, $optional + 112 + 8 * $Index) }
    $imports = [Collections.Generic.List[string]]::new()
    $delay = [Collections.Generic.List[string]]::new()
    $functions = @{}
    $rva = & $directory 1
    if ($rva) {
        for ($o = & $toOffset $rva; ; $o += 20) {
            $nameRva = [BitConverter]::ToUInt32($bytes, $o + 12)
            if ($nameRva -eq 0) { break }
            $dll = & $name $nameRva
            $imports.Add($dll)
            # Import lookup table (or the address table when it is absent): 64-bit thunks, by name unless bit 63 is set.
            $thunk = [BitConverter]::ToUInt32($bytes, $o)
            if ($thunk -eq 0) { $thunk = [BitConverter]::ToUInt32($bytes, $o + 16) }
            $names = [Collections.Generic.List[string]]::new()
            for ($t = & $toOffset $thunk; ; $t += 8) {
                $entry = [BitConverter]::ToUInt64($bytes, $t)
                if ($entry -eq 0) { break }
                if ($bytes[$t + 7] -lt 0x80) { $names.Add((& $name ([uint32]([BitConverter]::ToUInt32($bytes, $t) -band 0x7FFFFFFF) + 2))) }
            }
            $functions[$dll.ToLowerInvariant()] = @($names)
        }
    }
    # IMAGE_LOAD_CONFIG_DIRECTORY64.DependentLoadFlags (offset 78) sets the search flags of the static imports.
    $dependentLoadFlags = $null
    $rva = & $directory 10
    if ($rva) {
        $o = & $toOffset $rva
        if ([BitConverter]::ToUInt32($bytes, $o) -ge 80) { $dependentLoadFlags = [BitConverter]::ToUInt16($bytes, $o + 78) }
    }
    $rva = & $directory 13
    if ($rva) {
        for ($o = & $toOffset $rva; ; $o += 32) {
            $nameRva = [BitConverter]::ToUInt32($bytes, $o + 4)
            if ($nameRva -eq 0) { break }
            $delay.Add((& $name $nameRva))
        }
    }
    return @{ Machine = $machine; Subsystem = $subsystem; Imports = @($imports); DelayImports = @($delay); Functions = $functions
        DependentLoadFlags = $dependentLoadFlags }
}

# Machine, needed libraries and run paths of an ELF64 image, read from its dynamic section.
function Get-ElfImports([string]$Path) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    if ([BitConverter]::ToUInt32($bytes, 0) -ne 0x464C457F -or $bytes[4] -ne 2 -or $bytes[5] -ne 1) { throw 'Not a little-endian ELF64 image' }
    $table = [int][BitConverter]::ToUInt64($bytes, 32)
    $segments = for ($i = 0; $i -lt [BitConverter]::ToUInt16($bytes, 56); $i++) {
        $at = $table + $i * [BitConverter]::ToUInt16($bytes, 54)
        @{ Type = [BitConverter]::ToUInt32($bytes, $at); Raw = [BitConverter]::ToUInt64($bytes, $at + 8)
            Va = [BitConverter]::ToUInt64($bytes, $at + 16); Size = [BitConverter]::ToUInt64($bytes, $at + 32) }
    }
    $dynamic = @($segments | Where-Object { $_.Type -eq 2 })
    if ($dynamic.Count -ne 1) { throw 'Not a dynamically linked image' }
    $entries = for ($at = [int]$dynamic[0].Raw; [BitConverter]::ToInt64($bytes, $at) -ne 0; $at += 16) {
        @{ Tag = [BitConverter]::ToInt64($bytes, $at); Value = [BitConverter]::ToUInt64($bytes, $at + 8) }
    }
    $strings = @($entries | Where-Object { $_.Tag -eq 5 })[0].Value   # DT_STRTAB, an address: PT_LOAD gives its offset
    $load = @($segments | Where-Object { $_.Type -eq 1 -and $strings -ge $_.Va -and $strings -lt $_.Va + $_.Size })[0]
    $text = { param([long]$Tag) foreach ($entry in $entries) { if ($entry.Tag -eq $Tag) {
        $o = [int]($strings - $load.Va + $load.Raw + $entry.Value); $e = $o; while ($bytes[$e] -ne 0) { $e++ }
        [Text.Encoding]::UTF8.GetString($bytes, $o, $e - $o) } } }
    return @{ Machine = [BitConverter]::ToUInt16($bytes, 18); Needed = @(& $text 1); RunPaths = @(@(& $text 15) + @(& $text 29)) }
}

# Machine-readable component records of third_party/README.md.
function Read-ThirdParty {
    $components = [Collections.Generic.List[object]]::new()
    $current = $null
    foreach ($line in Get-Content -LiteralPath (Join-Path $thirdParty 'README.md') -Encoding utf8) {
        if ($line -match '^- SBOM component: `([^`]+)` `([^`]+)` `([^`]+)`$') {
            $current = [ordered]@{ name = $Matches[1]; version = $Matches[2]; license = $Matches[3]; upstream = $null
                notices = [Collections.Generic.List[string]]::new(); files = [ordered]@{} }
            $components.Add($current)
        } elseif ($null -eq $current) {
            continue
        } elseif ($line -match '^- SBOM notice: `([^`]+)`$') {
            $current.notices.Add($Matches[1])
        } elseif ($line -match '^- SBOM file: `([^`]+)` `([0-9a-fA-F]{64})`$') {
            $current.files[$Matches[1]] = $Matches[2].ToLowerInvariant()
        } elseif ($line -match '^- Upstream: (https?://[^ ;]+)' -and $null -eq $current.upstream) {
            $current.upstream = $Matches[1]
        } elseif ($line -match '^## ') {
            $current = $null
        }
    }
    return $components
}

# Fixtures: glTF binary writer for float positions, optional float UVs and uint32 indices.
function Write-Glb([string]$Path, [double[]]$Positions, $Uvs, [uint32[]]$Indices) {
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    foreach ($v in $Positions) { $writer.Write([single]$v) }
    if ($null -ne $Uvs) { foreach ($v in $Uvs) { $writer.Write([single]$v) } }
    foreach ($i in $Indices) { $writer.Write([uint32]$i) }
    $bytes = $memory.ToArray()
    $writer.Dispose(); $memory.Dispose()
    $count = $Positions.Count / 3
    $min = @(0, 1, 2 | ForEach-Object { $axis = $_; ($(for ($k = $axis; $k -lt $Positions.Count; $k += 3) { $Positions[$k] }) | Measure-Object -Minimum).Minimum })
    $max = @(0, 1, 2 | ForEach-Object { $axis = $_; ($(for ($k = $axis; $k -lt $Positions.Count; $k += 3) { $Positions[$k] }) | Measure-Object -Maximum).Maximum })
    $attributes = @{ POSITION = 0 }
    $views = @(@{ buffer = 0; byteOffset = 0; byteLength = 12 * $count })
    $accessors = @(@{ bufferView = 0; componentType = 5126; count = $count; type = 'VEC3'; min = $min; max = $max })
    $offset = 12 * $count
    if ($null -ne $Uvs) {
        $attributes.TEXCOORD_0 = 1
        $views += @{ buffer = 0; byteOffset = $offset; byteLength = 8 * $count }
        $accessors += @{ bufferView = 1; componentType = 5126; count = $count; type = 'VEC2' }
        $offset += 8 * $count
    }
    $views += @{ buffer = 0; byteOffset = $offset; byteLength = 4 * $Indices.Count }
    $accessors += @{ bufferView = $views.Count - 1; componentType = 5125; count = $Indices.Count; type = 'SCALAR' }
    $doc = @{ asset = @{ version = '2.0' }; scene = 0; scenes = @(@{ nodes = @(0) }); nodes = @(@{ mesh = 0 })
        meshes = @(@{ primitives = @(@{ attributes = $attributes; indices = $accessors.Count - 1; mode = 4 }) })
        buffers = @(@{ byteLength = $bytes.Length }); bufferViews = $views; accessors = $accessors }
    $json = [Text.Encoding]::UTF8.GetBytes(($doc | ConvertTo-Json -Depth 20 -Compress))
    $jsonSize = [int]([Math]::Ceiling($json.Length / 4.0) * 4)
    $binSize = [int]([Math]::Ceiling($bytes.Length / 4.0) * 4)
    $file = [IO.File]::Create($Path)
    $out = [IO.BinaryWriter]::new($file)
    try {
        foreach ($value in [uint32[]]@(0x46546C67, 2, (28 + $jsonSize + $binSize), $jsonSize, 0x4E4F534A)) { $out.Write($value) }
        $out.Write([byte[]]$json)
        for ($i = $json.Length; $i -lt $jsonSize; $i++) { $out.Write([byte]32) }
        $out.Write([uint32]$binSize); $out.Write([uint32]0x004E4942); $out.Write([byte[]]$bytes)
        for ($i = $bytes.Length; $i -lt $binSize; $i++) { $out.Write([byte]0) }
    } finally { $out.Dispose(); $file.Dispose() }
}

# 1 x 1 m grid of N x N cells in the XY plane at height Z, normal +Z, UVs over the 0..1 tile (glTF v = 1 - v_udim).
# Two-bone tube along +Y (0..1 m, radius 0.1 m), copied from ops_export_tests.ps1.
function Write-Tube([string]$Path, [string]$Name, [switch]$NoUv) {
    $rings = 21; $segments = 12; $radius = 0.1
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    for ($r = 0; $r -lt $rings; $r++) { for ($s = 0; $s -lt $segments; $s++) {
        $angle = 2.0 * [Math]::PI * $s / $segments
        $writer.Write([single]($radius * [Math]::Cos($angle))); $writer.Write([single]($r * 0.05))
        $writer.Write([single]($radius * [Math]::Sin($angle))) } }
    $count = $rings * $segments
    $positions = 12 * $count
    $uvBytes = 0
    if (-not $NoUv) {
        for ($r = 0; $r -lt $rings; $r++) { for ($s = 0; $s -lt $segments; $s++) {
            $writer.Write([single]($s / $segments)); $writer.Write([single](1.0 - $r / ($rings - 1))) } }
        $uvBytes = 8 * $count
    }
    $indexCount = 0
    for ($r = 0; $r -lt $rings - 1; $r++) { for ($s = 0; $s -lt $segments; $s++) {
        $a = [uint32]($r * $segments + $s); $b = [uint32]($r * $segments + ($s + 1) % $segments)
        $c = [uint32]($b + $segments); $d = [uint32]($a + $segments)
        foreach ($i in @($a, $c, $b, $a, $d, $c)) { $writer.Write([uint32]$i) }
        $indexCount += 6 } }
    $bytes = $memory.ToArray()
    $writer.Dispose(); $memory.Dispose()
    $attributes = @{ POSITION = 0 }
    $views = @(@{ buffer = 0; byteOffset = 0; byteLength = $positions })
    $accessors = @(@{ bufferView = 0; componentType = 5126; count = $count; type = 'VEC3'; min = @(-$radius, 0, -$radius); max = @($radius, 1, $radius) })
    if (-not $NoUv) {
        $views += @{ buffer = 0; byteOffset = $positions; byteLength = $uvBytes }
        $accessors += @{ bufferView = 1; componentType = 5126; count = $count; type = 'VEC2' }
        $attributes.TEXCOORD_0 = 1
    }
    $views += @{ buffer = 0; byteOffset = $positions + $uvBytes; byteLength = 4 * $indexCount }
    $accessors += @{ bufferView = $views.Count - 1; componentType = 5125; count = $indexCount; type = 'SCALAR' }
    $node = @{ mesh = 0 }
    if ($Name) { $node.name = $Name }
    $doc = @{
        asset = @{ version = '2.0' }; scene = 0; scenes = @(@{ nodes = @(0) }); nodes = @($node)
        meshes = @(@{ primitives = @(@{ attributes = $attributes; indices = $accessors.Count - 1; mode = 4 }) })
        buffers = @(@{ byteLength = $bytes.Length }); bufferViews = $views; accessors = $accessors
    }
    $json = [Text.Encoding]::UTF8.GetBytes(($doc | ConvertTo-Json -Depth 20 -Compress))
    $jsonSize = [int]([Math]::Ceiling($json.Length / 4.0) * 4)
    $binSize = [int]([Math]::Ceiling($bytes.Length / 4.0) * 4)
    $file = [IO.File]::Create($Path)
    $writer = [IO.BinaryWriter]::new($file)
    try {
        foreach ($value in [uint32[]]@(0x46546C67, 2, (28 + $jsonSize + $binSize), $jsonSize, 0x4E4F534A)) { $writer.Write($value) }
        $writer.Write([byte[]]$json)
        for ($i = $json.Length; $i -lt $jsonSize; $i++) { $writer.Write([byte]32) }
        $writer.Write([uint32]$binSize); $writer.Write([uint32]0x004E4942); $writer.Write([byte[]]$bytes)
        for ($i = $bytes.Length; $i -lt $binSize; $i++) { $writer.Write([byte]0) }
    } finally { $writer.Dispose(); $file.Dispose() }
}

function Write-Grid([string]$Path, [int]$N, [double]$Z) {
    $positions = [Collections.Generic.List[double]]::new(); $uvs = [Collections.Generic.List[double]]::new()
    $indices = [Collections.Generic.List[uint32]]::new()
    for ($y = 0; $y -le $N; $y++) { for ($x = 0; $x -le $N; $x++) {
        $positions.AddRange([double[]]@(($x / $N), ($y / $N), $Z)); $uvs.AddRange([double[]]@(($x / $N), (1.0 - $y / $N))) } }
    for ($y = 0; $y -lt $N; $y++) { for ($x = 0; $x -lt $N; $x++) {
        $a = [uint32]($y * ($N + 1) + $x); $b = $a + 1; $d = [uint32]($a + $N + 1); $c = $d + 1
        $indices.AddRange([uint32[]]@($a, $b, $c, $a, $c, $d)) } }
    Write-Glb $Path $positions.ToArray() $uvs.ToArray() $indices.ToArray()
}

function Write-Json([string]$Path, $Value) {
    [IO.File]::WriteAllText($Path, ($Value | ConvertTo-Json -Depth 20), [Text.UTF8Encoding]::new($false))
}

try {
    [IO.Directory]::CreateDirectory($fixtures) | Out-Null
    [IO.Directory]::CreateDirectory($outputs) | Out-Null

    # ---- Package: install to a fresh prefix, exactly two files ----
    if ($Package) {
        [IO.Directory]::CreateDirectory($prefix) | Out-Null
        Get-ChildItem -LiteralPath $Package -Force | Copy-Item -Destination $prefix -Recurse
        $result.package_source = [IO.Path]::GetFullPath($Package)
    } else {
        $install = & $CMake --install $Build --config $Config --prefix $prefix 2>&1
        Check 'package.install' ($LASTEXITCODE -eq 0) @{ prefix = $prefix; log = (@($install) -join "`n") }
    }
    $entries = @(Get-ChildItem -LiteralPath $prefix -Recurse -Force | ForEach-Object { [IO.Path]::GetRelativePath($prefix, $_.FullName) } | Sort-Object)
    $exeName = $IsWindows ? 'UzAsset3D.exe' : 'UzAsset3D'
    $window = @(if ($IsLinux -and $entries -contains 'UzAsset3DWorkbench') { 'UzAsset3DWorkbench', 'UzAsset3DWorkbench.imgui-license.txt' })
    Check 'package.exactly_exe_sbom_and_checksums' (($entries -join '|') -eq ((@($exeName, 'UzAsset3D.sbom.json', 'UzAsset3D.sha256') + $window) -join '|')) @{ entries = $entries }
    $exe = Join-Path $prefix $exeName
    $sbomPath = Join-Path $prefix 'UzAsset3D.sbom.json'
    $sumsPath = Join-Path $prefix 'UzAsset3D.sha256'
    $result.package = [ordered]@{ entries = $entries; exe_bytes = (Get-Item -LiteralPath $exe).Length; exe_sha256 = (Hash $exe)
        sbom_bytes = (Get-Item -LiteralPath $sbomPath).Length; sbom_sha256 = (Hash $sbomPath); sha256_manifest = (Hash $sumsPath) }
    $expectedSums = -join (@($exeName, 'UzAsset3D.sbom.json') + $window | ForEach-Object { "$(Hash (Join-Path $prefix $_))  $_`n" })
    Check 'package.checksum_manifest_matches' ([IO.File]::ReadAllText($sumsPath) -ceq $expectedSums) @{ manifest = [IO.File]::ReadAllText($sumsPath) }

    if ($IsWindows) {
        # ---- PE import inventory ----
        # Allow-list: Windows system DLLs the executable may import, each for a known use. A new import fails this check
        # until it is reviewed and added here.
        $allowList = @{ 'bcrypt.dll' = 'SHA-256'; 'comctl32.dll' = 'workbench common controls'; 'comdlg32.dll' = 'workbench file dialogs'
            'gdi32.dll' = 'workbench drawing'; 'kernel32.dll' = 'Win32 base'; 'ole32.dll' = 'workbench shell dialogs'
            'user32.dll' = 'workbench windows'; 'ws2_32.dll' = 'loopback jobs API' }
        $pe = Get-PeImports $exe
        $inventory = foreach ($dll in @($pe.Imports) + @($pe.DelayImports)) {
            $inSystem = Test-Path -LiteralPath (Join-Path $system32 $dll)
            [ordered]@{ dll = $dll.ToLowerInvariant(); delay_loaded = (@($pe.DelayImports) -contains $dll); in_system32 = $inSystem
                allowed = ($inSystem -and $allowList.ContainsKey($dll.ToLowerInvariant())) }
        }
        $inventory = @($inventory | Sort-Object { $_.dll })
        $result.pe = [ordered]@{ machine = ('0x{0:X4}' -f $pe.Machine); subsystem = $pe.Subsystem; imports = $inventory
            dependent_load_flags = $pe.DependentLoadFlags }
        Check 'pe.x64' ($pe.Machine -eq 0x8664) @{ machine = $result.pe.machine }
        Check 'pe.imports_only_allow_listed_system_dlls' (@($inventory | Where-Object { -not $_.allowed }).Count -eq 0) @{
            disallowed = @($inventory | Where-Object { -not $_.allowed } | ForEach-Object { $_.dll }) }
        $binaries = @(Get-ChildItem -LiteralPath $prefix -Recurse -File | Where-Object { $_.Extension -in @('.exe', '.dll') })
        Check 'pe.only_shipped_binary_is_the_exe' ($binaries.Count -eq 1 -and $binaries[0].Name -eq 'UzAsset3D.exe') @{
            binaries = @($binaries | ForEach-Object { $_.Name }) }
        Check 'pe.static_imports_from_system32_only' ($pe.DependentLoadFlags -eq 0x800) @{ dependent_load_flags = $pe.DependentLoadFlags }
        Check 'pe.imports_SetDefaultDllDirectories' (@($pe.Functions['kernel32.dll']) -contains 'SetDefaultDllDirectories')
        # Cross-check with dumpbin /dependents from the MSVC tools that built the package (required on the build machine).
        $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
        $dumpbin = $null
        if (Test-Path -LiteralPath $vswhere) {
            $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
            if ($vs) {
                $dumpbin = Get-ChildItem -Path (Join-Path $vs 'VC/Tools/MSVC/*/bin/Hostx64/x64/dumpbin.exe') -ErrorAction SilentlyContinue |
                    Sort-Object FullName -Descending | Select-Object -First 1 | ForEach-Object { $_.FullName }
            }
        }
        if ($Package -and $null -eq $dumpbin) { $result.not_run = @('pe.dumpbin_agrees: no MSVC tools on this machine') }
        else { Check 'pe.dumpbin_available' ($null -ne $dumpbin) @{ vswhere = $vswhere } }
        $result.pe.dumpbin = [Collections.Generic.List[object]]::new()
        if ($dumpbin) {
            foreach ($binary in $binaries) {
                $own = Get-PeImports $binary.FullName
                $lines = & $dumpbin /nologo /dependents $binary.FullName
                $code = $LASTEXITCODE
                $listed = [Collections.Generic.List[string]]::new(); $inside = $false
                foreach ($line in $lines) {
                    if ($line -match 'has the following (delay load )?dependencies') { $inside = $true; continue }
                    if ($line.Trim() -match '^Summary') { break }
                    if ($inside -and $line.Trim() -match '^[A-Za-z0-9_.-]+\.dll$') { $listed.Add($line.Trim().ToLowerInvariant()) }
                }
                $parser = @(@($own.Imports) + @($own.DelayImports) | ForEach-Object { $_.ToLowerInvariant() } | Sort-Object -Unique)
                $theirs = @($listed | Sort-Object -Unique)
                $result.pe.dumpbin.Add([ordered]@{ tool = $dumpbin; binary = $binary.Name; dependents = $theirs })
                Check "pe.dumpbin_agrees.$($binary.Name)" ($code -eq 0 -and ($parser -join '|') -eq ($theirs -join '|')) @{ parser = $parser; dumpbin = $theirs }
            }
        }
    } else {
        # ---- ELF import inventory ----
        # Allow-list: system libraries a program may need, each for a known use. A new one fails this check until it is
        # reviewed and added here.
        $allowList = @{ 'libc.so.6' = 'C library'; 'libm.so.6' = 'C library'; 'ld-linux-x86-64.so.2' = 'loader' }
        $windowList = @{ 'libfontconfig.so.1' = 'workbench fonts'; 'libSDL3.so.0' = 'workbench window' }
        $binaries = @(Get-ChildItem -LiteralPath $prefix -Recurse -File | Where-Object {
            $head = [byte[]]::new(4); $file = [IO.File]::OpenRead($_.FullName); $null = $file.Read($head, 0, 4); $file.Dispose()
            [BitConverter]::ToUInt32($head, 0) -eq 0x464C457F } | Sort-Object Name)
        $names = @($binaries | ForEach-Object { $_.Name })
        Check 'elf.only_shipped_binaries_are_the_programs' (($names -join '|') -ceq ((@($exeName) + @($window | Select-Object -First 1)) -join '|')) @{ binaries = $names }
        $readelf = (Get-Command readelf -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1)?.Source
        if ($Package -and $null -eq $readelf) { $result.not_run = @('elf.readelf_agrees: no binutils on this machine') }
        else { Check 'elf.readelf_available' ($null -ne $readelf) }
        $result.elf = [Collections.Generic.List[object]]::new()
        foreach ($binary in $binaries) {
            $elf = Get-ElfImports $binary.FullName
            $result.elf.Add([ordered]@{ binary = $binary.Name; machine = ('0x{0:X4}' -f $elf.Machine); needed = $elf.Needed; run_paths = $elf.RunPaths })
            Check "elf.x64.$($binary.Name)" ($elf.Machine -eq 62) @{ machine = $elf.Machine }
            Check "elf.runs.$($binary.Name)" ($binary.UnixFileMode.HasFlag([IO.UnixFileMode]::UserExecute)) @{ mode = "$($binary.UnixFileMode)" }
            $disallowed = @($elf.Needed | Where-Object { -not $allowList.ContainsKey($_) -and -not ($window -contains $binary.Name -and $windowList.ContainsKey($_)) })
            Check "elf.needs_only_allow_listed_libraries.$($binary.Name)" ($disallowed.Count -eq 0) @{ disallowed = $disallowed }
            Check "elf.no_run_path.$($binary.Name)" ($elf.RunPaths.Count -eq 0) @{ run_paths = $elf.RunPaths }
            if ($readelf) {
                $theirs = @(& env LC_ALL=C $readelf --dynamic --wide $binary.FullName | Where-Object { $_ -match '\(NEEDED\).*\[(.+)\]' } | ForEach-Object { $Matches[1] })
                Check "elf.readelf_agrees.$($binary.Name)" ($LASTEXITCODE -eq 0 -and ($elf.Needed -join '|') -ceq ($theirs -join '|')) @{ parser = $elf.Needed; readelf = $theirs }
            }
        }
    }

    # ---- Pinned third-party sources ----
    $components = @(Read-ThirdParty)
    Check 'third_party.components_listed' ($components.Count -gt 0) @{ count = $components.Count }
    $listed = @{}
    $mismatch = [Collections.Generic.List[object]]::new()
    foreach ($component in $components) {
        Check "third_party.$($component.name).has_files_notice_upstream" ($component.files.Count -gt 0 -and
            $component.notices.Count -gt 0 -and $null -ne $component.upstream)
        foreach ($path in $component.files.Keys) {
            $listed[$path.ToLowerInvariant()] = $true
            $full = Join-Path $thirdParty $path
            $actual = if (Test-Path -LiteralPath $full) { Hash $full } else { 'missing' }
            if ($actual -ne $component.files[$path]) { $mismatch.Add([ordered]@{ file = $path; readme = $component.files[$path]; disk = $actual }) }
        }
    }
    Check 'third_party.disk_hashes_match_readme' ($mismatch.Count -eq 0) @{ files = $listed.Count; mismatches = @($mismatch) }
    $exempt = @('readme.md', '.gitattributes', 'httplib.provenance.md')
    $unlisted = @(Get-ChildItem -LiteralPath $thirdParty -Recurse -File | ForEach-Object {
        ([IO.Path]::GetRelativePath($thirdParty, $_.FullName) -replace '\\', '/') } |
        Where-Object { $exempt -notcontains $_.ToLowerInvariant() -and -not $listed.ContainsKey($_.ToLowerInvariant()) })
    Check 'third_party.every_file_listed' ($unlisted.Count -eq 0) @{ unlisted = $unlisted }
    $provenance = Get-Content -LiteralPath (Join-Path $thirdParty 'httplib.PROVENANCE.md') -Raw
    $httplib = @($components | Where-Object { $_.name -eq 'cpp-httplib' })[0]
    Check 'third_party.httplib_provenance_agrees' (
        $provenance -match 'Header SHA-256: `([0-9A-Fa-f]{64})`' -and $Matches[1].ToLowerInvariant() -eq $httplib.files['httplib.h'] -and
        $provenance -match 'License SHA-256: `([0-9A-Fa-f]{64})`' -and $Matches[1].ToLowerInvariant() -eq $httplib.files['httplib.LICENSE'])

    # ---- Offline environment ----
    $offenders = @('python.exe', 'python3.exe', 'py.exe', 'node.exe', 'npm.cmd') | Where-Object { Test-Path -LiteralPath (Join-Path $system32 $_) }
    $result.environment = [ordered]@{ path = $system32; python_or_node_in_path = @($offenders); network = 'not used: no operation contacts a network' }
    Check 'environment.no_python_or_node_on_sanitized_path' (@($offenders).Count -eq 0) @{ found = @($offenders) }

    # ---- Notices ----
    $runs = [Collections.Generic.List[object]]::new()
    $licenses = Invoke-Sanitized $exe @('--licenses') 60
    $runs.Add([ordered]@{ command = '--licenses'; exit = $licenses.Code; wall_ms = $licenses.WallMs; peak_working_set_bytes = $licenses.PeakWorkingSetBytes })
    $notices = Normalize $licenses.Out
    Check 'licenses.exit_0' ($licenses.Code -eq 0) @{ stderr = $licenses.Err }
    foreach ($component in $components) {
        $missing = @($component.notices | Where-Object { -not $notices.Contains((Normalize $_)) })
        if (-not $notices.Contains($component.name)) { $missing += "component name $($component.name)" }
        foreach ($path in $component.files.Keys) {
            if ([IO.Path]::GetFileName($path) -match 'LICENSE') {
                $text = (Normalize ([IO.File]::ReadAllText((Join-Path $thirdParty $path)))).Trim()
                if (-not $notices.Contains($text)) { $missing += "full text of $path" }
            }
        }
        Check "licenses.$($component.name)" ($missing.Count -eq 0) @{ missing = $missing }
    }

    # ---- SBOM ----
    $sbom = Get-Content -LiteralPath $sbomPath -Raw | ConvertFrom-Json -AsHashtable -Depth 64
    $version = Invoke-Sanitized $exe @('--version') 60
    $runs.Add([ordered]@{ command = '--version'; exit = $version.Code; wall_ms = $version.WallMs; peak_working_set_bytes = $version.PeakWorkingSetBytes })
    Check 'sbom.cyclonedx_1_5' ($sbom.bomFormat -eq 'CycloneDX' -and $sbom.specVersion -eq '1.5' -and $sbom.version -eq 1)
    Check 'sbom.application_matches_version' ($version.Code -eq 0 -and $sbom.metadata.component.name -eq 'UzAsset3D' -and
        $version.Out.Contains("UzAsset3D Toolbox $($sbom.metadata.component.version) ")) @{ sbom = $sbom.metadata.component.version; version = $version.Out.Trim() }
    $sbomComponents = @($sbom.components)
    Check 'sbom.component_count' ($sbomComponents.Count -eq $components.Count) @{ sbom = $sbomComponents.Count; readme = $components.Count }
    foreach ($component in $components) {
        $entry = @($sbomComponents | Where-Object { $_.name -eq $component.name })
        $problems = @()
        if ($entry.Count -ne 1) { $problems += 'missing or duplicated' } else {
            $entry = $entry[0]
            if ($entry.type -ne 'library' -or $entry.version -ne $component.version) { $problems += 'type/version' }
            if (@($entry.licenses).Count -ne 1 -or $entry.licenses[0].expression -ne $component.license) { $problems += 'license' }
            if (@($entry.externalReferences | Where-Object { $_.type -eq 'vcs' -and $_.url -eq $component.upstream }).Count -ne 1) { $problems += 'upstream' }
            $files = @{}
            foreach ($file in @($entry.components)) { $files[$file.name] = @($file.hashes | Where-Object { $_.alg -eq 'SHA-256' })[0].content }
            if ($files.Count -ne $component.files.Count) { $problems += 'file count' }
            foreach ($path in $component.files.Keys) {
                if ($files["Toolbox/third_party/$path"] -ne $component.files[$path]) { $problems += "hash $path" }
            }
            if (@($sbom.dependencies[0].dependsOn) -notcontains $entry.'bom-ref') { $problems += 'dependency' }
        }
        Check "sbom.$($component.name)" ($problems.Count -eq 0) @{ problems = $problems }
    }

    # ---- Offline smoke: help and registry ----
    $help = Invoke-Sanitized $exe @('--help') 60
    $runs.Add([ordered]@{ command = '--help'; exit = $help.Code; wall_ms = $help.WallMs; peak_working_set_bytes = $help.PeakWorkingSetBytes })
    Check 'smoke.help' ($help.Code -eq 0 -and $help.Out.Contains('Usage: UzAsset3D')) @{ stderr = $help.Err }
    $operations = Invoke-Sanitized $exe @('operations') 60
    $runs.Add([ordered]@{ command = 'operations'; exit = $operations.Code; wall_ms = $operations.WallMs; peak_working_set_bytes = $operations.PeakWorkingSetBytes })
    $registry = @($operations.Out | ConvertFrom-Json -AsHashtable -Depth 64)
    $namespaces = @($registry | ForEach-Object { $_.name.Split('.')[0] } | Sort-Object -Unique)
    Check 'smoke.operations' ($operations.Code -eq 0 -and $registry.Count -gt 0) @{ operations = $registry.Count; namespaces = $namespaces }

    # ---- Fixtures (inputs) in the non-ASCII folder ----
    $grid = Join-Path $fixtures 'grade baixa.glb'
    Write-Grid $grid 4 0.0
    $dense = Join-Path $fixtures 'grade densa.glb'
    Write-Grid $dense 16 0.0
    $high = Join-Path $fixtures 'grade alta.glb'
    Write-Grid $high 32 0.002
    $bone = { param([string]$Name, [int]$Parent, [double]$HeadY, [double]$TailY) [ordered]@{ name = $Name; parent = $Parent; head = @(0, $HeadY, 0); tail = @(0, $TailY, 0)
        bind = @(1, 0, 0, 0, 0, 1, 0, $HeadY, 0, 0, 1, 0, 0, 0, 0, 1); deform = $true } }
    Write-Json (Join-Path $fixtures 'esqueleto.json') ([ordered]@{ schema = 'uzasset.skeleton/1'; units = 'm'
        bones = @((& $bone 'lower' -1 0.0 0.5), (& $bone 'upper' 0 0.5 1.0)) })
    $strand = { param([string]$Group, $Points, [int]$Slot) [ordered]@{ group = $Group; points = $Points; root_width_m = 0.04; tip_width_m = 0.01
        root_taper_fraction = 0.1; root_taper_start = 0.35; cut_fraction = 1.0; slot = $Slot } }
    $strands = @(foreach ($x in @(-0.3, -0.1, 0.1, 0.3)) {
        & $strand 'mane' @(@($x, 0.5, 0.0), @(($x + 0.05), 0.65, 0.05), @(($x + 0.15), 0.8, 0.12), @(($x + 0.3), 0.9, 0.2)) -1 })
    Write-Json (Join-Path $fixtures 'curvas.json') ([ordered]@{ schema = 'uzasset.hair_curves/1'; units = 'm'
        atlas_slots = @(0..3 | ForEach-Object { [ordered]@{ u_min = $_ / 4.0; u_max = ($_ + 1) / 4.0; root_v = 1.0; tip_v = 0.0 } })
        strands = $strands })
    # The C++ fixture writers take narrow paths; they write to an ASCII folder and the result is copied in.
    $ascii = Join-Path $work 'fixture-tools'
    [IO.Directory]::CreateDirectory($ascii) | Out-Null
    & $ReferencesFixture --write-fixture (Join-Path $ascii 'Creature') | Out-Null
    Check 'fixture.references_written' ($LASTEXITCODE -eq 0)
    Copy-Item -LiteralPath (Join-Path $ascii 'Creature') -Destination (Join-Path $fixtures 'Criatura') -Recurse
    Write-Json (Join-Path $fixtures 'receita.json') @{ archetype = 'humanoid' }
    & $AssetsFixture (Join-Path $ascii 'assembly') | Out-Null
    Check 'fixture.assembly_written' ($LASTEXITCODE -eq 0)
    Copy-Item -LiteralPath (Join-Path $ascii 'assembly/set') -Destination (Join-Path $fixtures 'montagem') -Recurse
    # A tube to be dressed: the fitting body and a sleeve tied to it.
    $gear = Join-Path $ascii 'gear'
    [IO.Directory]::CreateDirectory($gear) | Out-Null
    & $FitFixture --scene $gear | Out-Null
    Check 'fixture.gear_written' ($LASTEXITCODE -eq 0)
    Copy-Item -LiteralPath $gear -Destination (Join-Path $fixtures 'peças') -Recurse
    Write-Json (Join-Path $fixtures 'peças/como.json') ([ordered]@{ mesh = 'Gear'; body = 'fit'; leave_out = @('head') })
    # A frozen synthetic production log (tests/production, made by make_fixtures.py), never a creature history.
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'production/sequence_review_checkpoint') -Destination (Join-Path $fixtures 'produção') -Recurse

    # The export smoke needs a named tube and weights made for it; the weights are an operation output, kept outside
    # the fixture tree whose hashes are checked.
    $tube = Join-Path $fixtures 'tubo nomeado.glb'
    Write-Tube $tube 'Tubo'
    $pesos = Join-Path $work 'pesos ação'
    $weightsRun = Invoke-Sanitized $exe @('op', 'rig.weights', '--source', "mesh=$tube", '--source',
        "skeleton=$(Join-Path $fixtures 'esqueleto.json')", '--seed-radius', '0.15', '--blend-width', '0.1', '--output-dir', $pesos) 300
    Check 'fixture.weights_written' ($weightsRun.Code -eq 0 -and (Test-Path -LiteralPath (Join-Path $pesos 'weights.json'))) @{ stderr = $weightsRun.Err.Trim() }
    # The delivery smoke: copies of the same tube, skeleton and weights beside a uzasset.delivery-manifest/1 document.
    $entrega = Join-Path $fixtures 'entrega ação'
    [IO.Directory]::CreateDirectory($entrega) | Out-Null
    Copy-Item -LiteralPath $tube -Destination (Join-Path $entrega 'tubo.glb')
    Copy-Item -LiteralPath (Join-Path $fixtures 'esqueleto.json') -Destination (Join-Path $entrega 'esqueleto.json')
    Copy-Item -LiteralPath (Join-Path $pesos 'weights.json') -Destination (Join-Path $entrega 'pesos.json')
    Write-Json (Join-Path $entrega 'entrega.json') ([ordered]@{ schema = 'uzasset.delivery-manifest/1'; name = 'Tubo'
        skeleton = 'esqueleto.json'; pieces = @([ordered]@{ name = 'tubo'; mesh = 'tubo.glb'; weights = 'pesos.json'
            materials = @([ordered]@{ domain = 0; name = 'MI_Tubo' }) }) })
    # The trim smoke: the same tube as a skinned GLB beside a uzasset.skin-trim/1 document.
    $recorte = Join-Path $fixtures 'recorte ação'
    [IO.Directory]::CreateDirectory($recorte) | Out-Null
    $pele = Join-Path $work 'pele ação'
    $skinRun = Invoke-Sanitized $exe @('op', 'export.skinned_glb', '--source', "mesh=$tube", '--source',
        "skeleton=$(Join-Path $fixtures 'esqueleto.json')", '--source', "weights=$(Join-Path $pesos 'weights.json')", '--output-dir', $pele) 300
    $skinned = @(Get-ChildItem -LiteralPath $pele -Filter '*.glb' -File -ErrorAction SilentlyContinue)
    Check 'fixture.skinned_written' ($skinRun.Code -eq 0 -and $skinned.Count -eq 1) @{ stderr = $skinRun.Err.Trim() }
    Copy-Item -LiteralPath $skinned[0].FullName -Destination (Join-Path $recorte 'tubo.glb')
    Write-Json (Join-Path $recorte 'recorte.json') ([ordered]@{ schema = 'uzasset.skin-trim/1'; name = 'tubo'
        pieces = @([ordered]@{ name = 'Tubo'; levels = @('tubo.glb') }) })
    # The import smoke: one triangle in a text FBX, Y-up, in centimetres.
    $triangle = Join-Path $fixtures 'triângulo.fbx'
    $axis = { param([string]$Name, [int]$Value) "  P: `"$Name`", `"int`", `"Integer`", `"`",$Value" }
    [IO.File]::WriteAllLines($triangle, @('; FBX 7.4.0 project file', 'FBXHeaderExtension:  {', ' FBXHeaderVersion: 1003', ' FBXVersion: 7400', '}',
        'GlobalSettings:  {', ' Version: 1000', ' Properties70:  {', (& $axis 'UpAxis' 1), (& $axis 'UpAxisSign' 1), (& $axis 'FrontAxis' 2),
        (& $axis 'FrontAxisSign' 1), (& $axis 'CoordAxis' 0), (& $axis 'CoordAxisSign' 1), '  P: "UnitScaleFactor", "double", "Number", "",1', ' }', '}',
        'Objects:  {', ' Geometry: 1, "Geometry::Triangulo", "Mesh" {', '  Vertices: *9 {', '   a: 0,0,0,100,0,0,0,100,0', '  }',
        '  PolygonVertexIndex: *3 {', '   a: 0,1,-3', '  }', ' }', ' Model: 2, "Model::Triangulo", "Mesh" {', '  Version: 232', ' }', '}',
        'Connections:  {', ' C: "OO",2,0', ' C: "OO",1,2', '}'))
    # The merge smoke: one triangle with normals, UV and a material slot, beside a uzasset.material-merge/1 document.
    $fusao = Join-Path $fixtures 'fusão ação'
    [IO.Directory]::CreateDirectory($fusao) | Out-Null
    [IO.File]::WriteAllLines((Join-Path $fusao 'pano.fbx'), @('; FBX 7.4.0 project file', 'FBXHeaderExtension:  {', ' FBXHeaderVersion: 1003', ' FBXVersion: 7400', '}',
        'GlobalSettings:  {', ' Version: 1000', ' Properties70:  {', (& $axis 'UpAxis' 1), (& $axis 'UpAxisSign' 1), (& $axis 'FrontAxis' 2),
        (& $axis 'FrontAxisSign' 1), (& $axis 'CoordAxis' 0), (& $axis 'CoordAxisSign' 1), '  P: "UnitScaleFactor", "double", "Number", "",1', ' }', '}',
        'Objects:  {', ' Geometry: 1, "Geometry::Pano", "Mesh" {', '  Vertices: *9 {', '   a: 0,0,0,100,0,0,0,100,0', '  }', '  PolygonVertexIndex: *3 {', '   a: 0,1,-3', '  }',
        '  LayerElementNormal: 0 {', '   MappingInformationType: "ByPolygonVertex"', '   ReferenceInformationType: "Direct"', '   Normals: *9 {', '    a: 0,0,1,0,0,1,0,0,1', '   }', '  }',
        '  LayerElementUV: 0 {', '   Name: "UVMap"', '   MappingInformationType: "ByPolygonVertex"', '   ReferenceInformationType: "Direct"', '   UV: *6 {', '    a: 0,0,1,0,0,1', '   }', '  }',
        '  LayerElementMaterial: 0 {', '   MappingInformationType: "AllSame"', '   ReferenceInformationType: "IndexToDirect"', '   Materials: *1 {', '    a: 0', '   }', '  }',
        '  Layer: 0 {', '   LayerElement:  {', '    Type: "LayerElementNormal"', '    TypedIndex: 0', '   }', '   LayerElement:  {', '    Type: "LayerElementUV"', '    TypedIndex: 0', '   }',
        '   LayerElement:  {', '    Type: "LayerElementMaterial"', '    TypedIndex: 0', '   }', '  }', ' }', ' Model: 2, "Model::Pano", "Mesh" {', '  Version: 232', ' }',
        ' Material: 3, "Material::Pano", "" {', '  Version: 102', ' }', '}', 'Connections:  {', ' C: "OO",2,0', ' C: "OO",1,2', ' C: "OO",3,2', '}'))
    Write-Json (Join-Path $fusao 'fusão.json') ([ordered]@{ schema = 'uzasset.material-merge/1'; name = 'pano'; sheet = [ordered]@{ size = 256 }
        materials = [ordered]@{ Pano = [ordered]@{ size = @(64, 64) } }; pieces = @([ordered]@{ id = 'Pano'; levels = @('pano.fbx') }) })
    # The eye smoke: one old ball of 1.2 cm in a shell of lids that open 50 degrees to the sides and 32 up and down, as a text
    # FBX (Y-up, centimetres, the look toward +Z), beside a uzasset.eye-fit/1 document in the Z-up metres of the toolbox.
    # eye.fit reads binary FBX only, so the program writes it again as one: import.fbx, then export.fbx.
    $olho = Join-Path $fixtures 'olho ação'
    [IO.Directory]::CreateDirectory($olho) | Out-Null
    $points = [Collections.Generic.List[double]]::new()
    $normals = [Collections.Generic.List[double]]::new()
    $uvs = [Collections.Generic.List[double]]::new()
    $indices = [Collections.Generic.List[int]]::new()
    $shell = { param([double]$Radius, [int]$Columns, [int]$Rows, [scriptblock]$From, [double]$To)
        $base = [int]($points.Count / 3)
        $unit = [Collections.Generic.List[double[]]]::new()
        foreach ($y in 0..$Rows) { foreach ($x in 0..$Columns) {
                $around = 2 * [Math]::PI * $x / $Columns; $first = & $From $around
                $angle = $first + ($To - $first) * $y / $Rows
                $n = [double[]]@(([Math]::Sin($angle) * [Math]::Cos($around)), ([Math]::Sin($angle) * [Math]::Sin($around)), [Math]::Cos($angle))
                $unit.Add($n); foreach ($c in $n) { $points.Add($Radius * $c) }
            } }
        foreach ($y in 0..($Rows - 1)) { foreach ($x in 0..($Columns - 1)) {
                $a = $y * ($Columns + 1) + $x; $b = $a + $Columns + 1
                foreach ($face in @(@($a, $b, ($b + 1)), @($a, ($b + 1), ($a + 1)))) {
                    foreach ($v in $face) {
                        $normals.AddRange($unit[$v]); $uvs.Add(($v % ($Columns + 1)) / $Columns); $uvs.Add([Math]::Floor($v / ($Columns + 1)) / $Rows)
                    }
                    $indices.Add($base + $face[0]); $indices.Add($base + $face[1]); $indices.Add(-($base + $face[2]) - 1)
                }
            } }
    }
    & $shell 1.2 24 12 { param($around) 0.0 } ([Math]::PI)
    & $shell 1.248 48 8 { param($around) [Math]::PI / 180 / [Math]::Sqrt([Math]::Pow([Math]::Cos($around) / 50, 2) + [Math]::Pow([Math]::Sin($around) / 32, 2)) } (108 * [Math]::PI / 180)
    $array = { param([string]$Name, $Values) "  $($Name): *$($Values.Count) {"; '   a: ' + (@($Values | ForEach-Object { $_.ToString('R', [Globalization.CultureInfo]::InvariantCulture) }) -join ','); '  }' }
    [IO.File]::WriteAllLines((Join-Path $work 'head-text.fbx'), [string[]]@('; FBX 7.4.0 project file', 'FBXHeaderExtension:  {', ' FBXHeaderVersion: 1003', ' FBXVersion: 7400', '}',
        'GlobalSettings:  {', ' Version: 1000', ' Properties70:  {', (& $axis 'UpAxis' 1), (& $axis 'UpAxisSign' 1), (& $axis 'FrontAxis' 2),
        (& $axis 'FrontAxisSign' 1), (& $axis 'CoordAxis' 0), (& $axis 'CoordAxisSign' 1), '  P: "UnitScaleFactor", "double", "Number", "",1', ' }', '}',
        'Objects:  {', ' Geometry: 1, "Geometry::Head", "Mesh" {', (& $array 'Vertices' $points), (& $array 'PolygonVertexIndex' $indices),
        '  LayerElementNormal: 0 {', '   MappingInformationType: "ByPolygonVertex"', '   ReferenceInformationType: "Direct"', (& $array 'Normals' $normals), '  }',
        '  LayerElementUV: 0 {', '   Name: "UVMap"', '   MappingInformationType: "ByPolygonVertex"', '   ReferenceInformationType: "Direct"', (& $array 'UV' $uvs), '  }',
        '  LayerElementMaterial: 0 {', '   MappingInformationType: "AllSame"', '   ReferenceInformationType: "IndexToDirect"', '   Materials: *1 {', '    a: 0', '   }', '  }',
        '  Layer: 0 {', '   LayerElement:  {', '    Type: "LayerElementNormal"', '    TypedIndex: 0', '   }', '   LayerElement:  {', '    Type: "LayerElementUV"', '    TypedIndex: 0', '   }',
        '   LayerElement:  {', '    Type: "LayerElementMaterial"', '    TypedIndex: 0', '   }', '  }', ' }', ' Model: 2, "Model::Head", "Mesh" {', '  Version: 232', ' }',
        ' Material: 3, "Material::Skin", "" {', '  Version: 102', ' }', '}', 'Connections:  {', ' C: "OO",2,0', ' C: "OO",1,2', ' C: "OO",3,2', '}'))
    $null = Invoke-Sanitized $exe @('op', 'import.fbx', (Join-Path $work 'head-text.fbx'), '--output-dir', (Join-Path $work 'head-read')) 300
    $document = @(Get-ChildItem -LiteralPath (Join-Path $work 'head-read') -Filter '*.uzsource' -File -ErrorAction SilentlyContinue)
    $headRun = Invoke-Sanitized $exe @('op', 'export.fbx', $document[0].FullName, '--output-dir', (Join-Path $work 'head-written')) 300
    $written = @(Get-ChildItem -LiteralPath (Join-Path $work 'head-written') -Filter '*.fbx' -File -ErrorAction SilentlyContinue)
    Check 'fixture.head_written' ($headRun.Code -eq 0 -and $written.Count -eq 1) @{ stderr = $headRun.Err.Trim() }
    Copy-Item -LiteralPath $written[0].FullName -Destination (Join-Path $olho 'head.fbx')
    Write-Json (Join-Path $olho 'olho.json') ([ordered]@{ schema = 'uzasset.eye-fit/1'; name = 'head'; levels = @('head.fbx')
        eyes = @([ordered]@{ id = 'eye'; middle = @(0, 0, 0); radius = 0.012; look = @(0, -1, 0) })
        picture = [ordered]@{ share = 0.66; iris = 0.5 }; materials = [ordered]@{ ball = 'Eye' }; knob = @{} })
    # One operation per registered namespace; each must complete (exit 0 clean, or 2 diagnostics found) and publish
    # its report. The grid uses the UDIM convention every operation reads (glTF v = 1 - v_udim; asset.inspect too since
    # 2026-10-20). Exit 2 still counts: a smoke run proves execution and publication, not a clean asset.
    $smoke = [ordered]@{
        'asset'      = @{ op = 'asset.inspect'; args = @($grid); report = 'asset.json' }
        'uv'         = @{ op = 'uv.islands'; args = @($grid); report = 'uv.json' }
        'geometry'   = @{ op = 'geometry.simplify'; args = @($dense, '--ratio', '0.5'); dir = 'geometria' }
        'bake'       = @{ op = 'bake.maps'; args = @('--source', "low=$grid", '--source', "high=$high", '--resolution', '64', '--ao-samples', '8',
            '--padding', '2', '--thickness-samples', '4', '--threads', '1'); dir = 'mapas' }
        'references' = @{ op = 'references.readiness'; args = @('--source', "manifest=$(Join-Path $fixtures 'Criatura/Concept/reference-package.json')",
            '--source', "recipe=$(Join-Path $fixtures 'receita.json')"); report = 'referências.json' }
        'assembly'   = @{ op = 'assembly.measure'; args = @('--source', "assembly=$(Join-Path $fixtures 'montagem/assembly.json')"); report = 'montagem.json' }
        'fit'        = @{ op = 'fit.ties'; args = @('--source', "input=$(Join-Path $fixtures 'peças/gear.uzsource')", '--source',
            "body=$(Join-Path $fixtures 'peças/body.uzsource')", '--source', "how=$(Join-Path $fixtures 'peças/como.json')"); dir = 'peças' }
        'hair'       = @{ op = 'hair.lod'; args = @('--source', "curves=$(Join-Path $fixtures 'curvas.json')", '--card-ratio', '0.5'); dir = 'cabelo' }
        'export'     = @{ op = 'export.skinned_glb'; args = @('--source', "mesh=$tube", '--source', "skeleton=$(Join-Path $fixtures 'esqueleto.json')",
            '--source', "weights=$(Join-Path $pesos 'weights.json')"); dir = 'exportação' }
        'import'     = @{ op = 'import.fbx'; args = @($triangle); dir = 'importação' }
        'rig'        = @{ op = 'rig.validate_skeleton'; args = @('--source', "skeleton=$(Join-Path $fixtures 'esqueleto.json')"); report = 'esqueleto.json' }
        'skin'       = @{ op = 'skin.trim'; args = @('--source', "manifest=$(Join-Path $recorte 'recorte.json')"); dir = 'recorte' }
        'eye'        = @{ op = 'eye.fit'; args = @('--source', "manifest=$(Join-Path $olho 'olho.json')"); dir = 'olho' }
        'material'   = @{ op = 'material.merge'; args = @('--source', "manifest=$(Join-Path $fusao 'fusão.json')", '--threads', '1'); dir = 'fusão' }
        'delivery'   = @{ op = 'delivery.consolidate'; args = @('--source', "manifest=$(Join-Path $entrega 'entrega.json')"); dir = 'entrega' }
        'production' = @{ op = 'production.inspect'; args = @('--source', "log=$(Join-Path $fixtures 'produção/Creatures/Undead/Ghoul/Project/production.json')",
            '--evaluation-unix-s', '1792000000'); report = 'produção.json' }
    }
    $uncovered = @($namespaces | Where-Object { -not $smoke.Contains($_) })
    Check 'smoke.every_namespace_has_an_operation' ($uncovered.Count -eq 0) @{ uncovered = $uncovered }
    $before = Tree-Hashes $fixtures
    $result.sources = $before
    foreach ($namespace in $smoke.Keys) {
        $entry = $smoke[$namespace]
        if (@($registry | Where-Object { $_.name -eq $entry.op }).Count -ne 1) { Check "smoke.$namespace.registered" $false @{ op = $entry.op }; continue }
        if ($entry.ContainsKey('dir')) {
            $target = Join-Path $outputs $entry.dir
            $reportPath = Join-Path $target 'report.json'
            $arguments = @('op', $entry.op) + $entry.args + @('--output-dir', $target)
        } else {
            $reportPath = Join-Path $outputs $entry.report
            $arguments = @('op', $entry.op) + $entry.args + @('--output', $reportPath)
        }
        $run = Invoke-Sanitized $exe $arguments 300
        $after = Tree-Hashes $fixtures
        $changed = @($before.Keys | Where-Object { -not $after.Contains($_) -or $after[$_] -ne $before[$_] }) + @($after.Keys | Where-Object { -not $before.Contains($_) })
        $parsed = $false
        if (Test-Path -LiteralPath $reportPath) { try { $null = Get-Content -LiteralPath $reportPath -Raw | ConvertFrom-Json -Depth 64; $parsed = $true } catch { } }
        $runs.Add([ordered]@{ command = "op $($entry.op)"; namespace = $namespace; exit = $run.Code; wall_ms = $run.WallMs
            peak_working_set_bytes = $run.PeakWorkingSetBytes; report = $parsed; sources_unchanged = ($changed.Count -eq 0) })
        Check "smoke.$namespace.$($entry.op)" ($run.Code -in @(0, 2) -and $parsed) @{ exit = $run.Code; stderr = $run.Err.Trim() }
        Check "smoke.$namespace.sources_unchanged" ($changed.Count -eq 0) @{ changed = $changed }
    }
    $result.runs = $runs
} catch {
    Check 'qualification.completed' $false @{ error = $_.Exception.Message; at = $_.InvocationInfo.PositionMessage }
} finally {
    $result.finished_utc = [DateTime]::UtcNow.ToString('o')
    $result.passed = ($failures -eq 0)
    $result.failed_checks = $failures
    if (-not $Report) {
        $Report = Join-Path $Build ('release-qualification/release-qualification-' + $startedUtc.ToString('yyyyMMddTHHmmssZ') + '.json')
    }
    [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Report)) | Out-Null
    [IO.File]::WriteAllText($Report, ($result | ConvertTo-Json -Depth 32), [Text.UTF8Encoding]::new($false))
    if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
}

Write-Host "release qualification: $($result.checks.Count - $failures)/$($result.checks.Count) checks passed; result $Report"
if ($failures) { exit 1 }
