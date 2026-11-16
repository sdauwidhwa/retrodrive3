param([string]$BuildDirectory = (Join-Path $PSScriptRoot '../build/cmake'))

$ErrorActionPreference = 'Stop'
$workspace = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$build = (Resolve-Path -LiteralPath $BuildDirectory).Path
$artifacts = Join-Path $workspace 'build/artifacts'
$client = Join-Path $artifacts 'retrodrive_client_tests.exe'
$output = Join-Path $artifacts 'test-output/terrain_performance'
New-Item -ItemType Directory -Force -Path $output | Out-Null
& cmake --build $build --target retrodrive_client_tests -j 4 *> (Join-Path $output 'build.log')
if ($LASTEXITCODE -ne 0) { throw "Build failed; see $output/build.log" }
$modes = @('RETRODRIVE_TERRAIN_MESH_BENCHMARK', 'RETRODRIVE_TERRAIN_SELFCHECK',
           'RETRODRIVE_PROFILE_TERRAIN_SELFCHECK', 'RETRODRIVE_PROFILE_SELFCHECK',
           'RETRODRIVE_PROFILE_TIMELINE_SELFCHECK')
$previous = @{}
foreach ($mode in $modes) {
    $previous[$mode] = [Environment]::GetEnvironmentVariable($mode, 'Process')
    [Environment]::SetEnvironmentVariable($mode, $null, 'Process')
}
Push-Location -LiteralPath $artifacts
try {
    $paths = @('--path-logs', (Join-Path $workspace 'logs/terrain-checks'), '--output-directory', $output)
    & $client --terrain @paths *> (Join-Path $output 'selfcheck.txt')
    if ($LASTEXITCODE -ne 0) { throw "Terrain correctness checks failed; see $output/selfcheck.txt" }
    & $client --mesh-benchmark @paths *> (Join-Path $output 'benchmark.txt')
    if ($LASTEXITCODE -ne 0) { throw "Mesh benchmark failed; see $output/benchmark.txt" }
    $rows = @(Import-Csv (Join-Path $output 'terrain_mesh_benchmark/terrain_mesh_regions.csv'))
    if ($rows.Count -ne 10 -or @($rows | Where-Object chunk_cells -ne 32).Count -or @($rows | Where-Object chunks -ne 1).Count) {
        throw 'Incomplete terrain benchmark table'
    }
    Write-Output 'PASS: terrain generation, geometry, seams, streaming, and mesh benchmark (32-cell world format)'
    Get-Content (Join-Path $output 'selfcheck.txt')
    Write-Output "Results: $output"
} finally {
    foreach ($mode in $modes) { [Environment]::SetEnvironmentVariable($mode, $previous[$mode], 'Process') }
    Pop-Location
}
