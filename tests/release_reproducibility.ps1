param(
    [string]$CMake = 'cmake',
    [string]$Generator = 'Visual Studio 17 2022',
    [string]$Config = 'Release',
    [string]$Report = '',
    [ValidateRange(1, 64)][int]$Jobs = 2,
    [string]$WorkRoot = '')
# phase28 1.1 reproducible package check. Configures, builds and installs the release package twice, from the same
# source tree into two fresh build folders with different paths (BUILD_TESTING=OFF, target UzAsset3D only), then
# compares every package file byte for byte. A difference fails the check and is reported with its byte ranges and,
# for the executable, the PE field each range falls in. Slow (two full builds); run directly or through CTest when
# configured with -DUZASSET_REPRODUCIBILITY_TEST=ON.

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$toolbox = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$startedUtc = [DateTime]::UtcNow
$scratchRoot = if ($WorkRoot) { [IO.Path]::GetFullPath($WorkRoot) } else { Join-Path $toolbox 'out/test-work' }
$work = [IO.Path]::GetFullPath((Join-Path $scratchRoot ('repro-' + [Guid]::NewGuid().ToString('N'))))
$result = [ordered]@{ schema = 'uzasset.release_reproducibility/1'; started_utc = $startedUtc.ToString('o'); config = $Config
    generator = $Generator; machine = $env:COMPUTERNAME; builds = [Collections.Generic.List[object]]::new() }

function Hash([string]$Path) { return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }

# Names the PE header field that holds a file offset of an image, or the section that contains it.
function Get-PeField([byte[]]$Bytes, [int]$Offset) {
    $pe = [BitConverter]::ToInt32($Bytes, 0x3C)
    $optional = $pe + 24
    if ($Offset -ge $pe + 8 -and $Offset -lt $pe + 12) { return 'COFF TimeDateStamp' }
    if ($Offset -ge $optional + 64 -and $Offset -lt $optional + 68) { return 'optional header CheckSum' }
    if ($Offset -lt $optional + [BitConverter]::ToUInt16($Bytes, $pe + 20)) { return 'PE headers' }
    $count = [BitConverter]::ToUInt16($Bytes, $pe + 6)
    $table = $optional + [BitConverter]::ToUInt16($Bytes, $pe + 20)
    for ($i = 0; $i -lt $count; $i++) {
        $at = $table + 40 * $i
        $raw = [BitConverter]::ToUInt32($Bytes, $at + 20); $size = [BitConverter]::ToUInt32($Bytes, $at + 16)
        if ($Offset -ge $raw -and $Offset -lt $raw + $size) { return 'section ' + [Text.Encoding]::ASCII.GetString($Bytes, $at, 8).TrimEnd([char]0) }
    }
    return 'outside sections'
}

function Compare-Bytes([string]$A, [string]$B) {
    $x = [IO.File]::ReadAllBytes($A); $y = [IO.File]::ReadAllBytes($B)
    $ranges = [Collections.Generic.List[object]]::new()
    $limit = [Math]::Min($x.Length, $y.Length)
    $i = 0
    while ($i -lt $limit -and $ranges.Count -lt 32) {
        if ($x[$i] -eq $y[$i]) { $i++; continue }
        $start = $i
        while ($i -lt $limit -and $x[$i] -ne $y[$i]) { $i++ }
        $field = if ($A.EndsWith('.exe')) { Get-PeField $x $start } else { $null }
        $ranges.Add([ordered]@{ offset = $start; length = $i - $start; field = $field })
    }
    return [ordered]@{ size_a = $x.Length; size_b = $y.Length; ranges = @($ranges) }
}

$failures = 0
try {
    foreach ($name in @('a', 'b')) {
        $build = Join-Path $work "build-$name"
        $prefix = Join-Path $work "package-$name"
        $timer = [Diagnostics.Stopwatch]::StartNew()
        $log = & $CMake -S $toolbox -B $build -G $Generator -A x64 -DBUILD_TESTING=OFF 2>&1
        if ($LASTEXITCODE -ne 0) { throw "configure $name failed:`n$($log -join "`n")" }
        $log = & $CMake --build $build --config $Config --target UzAsset3D --parallel $Jobs 2>&1
        if ($LASTEXITCODE -ne 0) { throw "build $name failed:`n$(@($log)[-40..-1] -join "`n")" }
        $log = & $CMake --install $build --config $Config --prefix $prefix 2>&1
        if ($LASTEXITCODE -ne 0) { throw "install $name failed:`n$($log -join "`n")" }
        $files = [ordered]@{}
        Get-ChildItem -LiteralPath $prefix -Recurse -File | Sort-Object FullName | ForEach-Object {
            $files[[IO.Path]::GetRelativePath($prefix, $_.FullName)] = [ordered]@{ bytes = $_.Length; sha256 = (Hash $_.FullName) } }
        $result.builds.Add([ordered]@{ name = $name; build_dir = $build; seconds = [Math]::Round($timer.Elapsed.TotalSeconds, 1); files = $files })
    }
    $a = $result.builds[0].files; $b = $result.builds[1].files
    $names = @(@($a.Keys) + @($b.Keys) | Sort-Object -Unique)
    $comparison = [Collections.Generic.List[object]]::new()
    foreach ($file in $names) {
        $entry = [ordered]@{ file = $file; identical = ($a.Contains($file) -and $b.Contains($file) -and $a[$file].sha256 -eq $b[$file].sha256) }
        if (-not $entry.identical) {
            $failures++
            if ($a.Contains($file) -and $b.Contains($file)) {
                $entry.difference = Compare-Bytes (Join-Path $work "package-a/$file") (Join-Path $work "package-b/$file")
            } else { $entry.difference = 'present in one package only' }
        }
        $comparison.Add($entry)
    }
    $result.comparison = $comparison
    $result.identical = ($failures -eq 0)
} catch {
    $failures++
    $result.error = $_.Exception.Message
} finally {
    $result.finished_utc = [DateTime]::UtcNow.ToString('o')
    $result.passed = ($failures -eq 0)
    if (-not $Report) {
        $Report = Join-Path $toolbox ('out/release-qualification/release-reproducibility-' + $startedUtc.ToString('yyyyMMddTHHmmssZ') + '.json')
    }
    [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Report)) | Out-Null
    [IO.File]::WriteAllText($Report, ($result | ConvertTo-Json -Depth 16), [Text.UTF8Encoding]::new($false))
    if (Test-Path -LiteralPath $work) {
        $resolvedWork = (Resolve-Path -LiteralPath $work).ProviderPath
        $resolvedRoot = (Resolve-Path -LiteralPath $scratchRoot).ProviderPath.TrimEnd([IO.Path]::DirectorySeparatorChar, [IO.Path]::AltDirectorySeparatorChar) + [IO.Path]::DirectorySeparatorChar
        if (-not $resolvedWork.StartsWith($resolvedRoot, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing cleanup outside the requested scratch root: $resolvedWork"
        }
        Remove-Item -LiteralPath $resolvedWork -Recurse -Force
    }
}

$summary = if ($result.Contains('comparison')) { ($result.comparison | ForEach-Object { "$($_.file)=$(if ($_.identical) { 'identical' } else { 'DIFFERENT' })" }) -join ', ' } else { $result.error }
Write-Host "release reproducibility: $summary; result $Report"
if ($failures) { exit 1 }
