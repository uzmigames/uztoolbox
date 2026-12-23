param([string]$OutputDirectory = (Join-Path $PSScriptRoot '../out/preview-fixture'))
$ErrorActionPreference = 'Stop'
$directory = [IO.Path]::GetFullPath($OutputDirectory)
[IO.Directory]::CreateDirectory($directory) | Out-Null
$path = Join-Path $directory 'qualification.uzscene'
if (Test-Path -LiteralPath $path) { throw "Fixture already exists: $path" }
$scene = @{
    entities = @(
        @{ name = 'QualificationCube'; components = @{
            transform = @{position = @(0,0,0); scale = @(1,1,1)}
            mesh = @{asset = 'builtin:cube'}
        } },
        @{ name = 'QualificationCamera'; components = @{
            transform = @{position = @(3,3,2)}
            camera = @{fov = 50; near = 0.05; far = 100; active = $true; look_at = @(0,0,0)}
        } },
        @{ name = 'QualificationLight'; components = @{
            # scene_loader.cpp parses Euler degrees; light_renderer.cpp rotates +X toward the sun.
            transform = @{rotation = @(-35,45,0)}
            light = @{type = 'directional'; color = @(1,1,1); intensity = 3}
        } }
    )
}
$scene | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $path -Encoding utf8NoBOM
[pscustomobject]@{ Path = $path; SHA256 = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant() }
