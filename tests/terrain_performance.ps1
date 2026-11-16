param([string]$BuildDirectory = (Join-Path $PSScriptRoot '../build'))

$ErrorActionPreference = 'Stop'
$workspace = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$build = (Resolve-Path -LiteralPath $BuildDirectory).Path
$client = Join-Path $build 'retrodrive_client_tests.exe'
$cache = Get-Content -LiteralPath (Join-Path $build 'CMakeCache.txt')
$originalSize = 32
foreach ($line in $cache) {
    if ($line -match '^RETRODRIVE_TERRAIN_CHUNK_CELLS:STRING=(16|32)$') { $originalSize = [int]$Matches[1] }
}
$modes = @('RETRODRIVE_TERRAIN_MESH_BENCHMARK', 'RETRODRIVE_TERRAIN_SELFCHECK',
           'RETRODRIVE_PROFILE_TERRAIN_SELFCHECK', 'RETRODRIVE_PROFILE_SELFCHECK',
           'RETRODRIVE_PROFILE_TIMELINE_SELFCHECK')
$previous = @{}
foreach ($mode in $modes) {
    $previous[$mode] = [Environment]::GetEnvironmentVariable($mode, 'Process')
    [Environment]::SetEnvironmentVariable($mode, $null, 'Process')
}
$output = Join-Path $build 'terrain_comparison'
New-Item -ItemType Directory -Force -Path $output | Out-Null
$configuredSize = $originalSize
function Build-ChunkSize([int]$size) {
    & cmake -S $workspace -B $build '-DFETCHCONTENT_UPDATES_DISCONNECTED=ON' '-DRETRODRIVE_BUILD_TESTS=ON' '-DRETRODRIVE_BUILD_CLIENT=ON' "-DRETRODRIVE_TERRAIN_CHUNK_CELLS=$size" *> (Join-Path $output "configure_$size.log")
    if ($LASTEXITCODE -ne 0) { throw "Configure failed; see terrain_comparison/configure_$size.log" }
    & cmake --build $build --target client retrodrive_client_tests -j 4 *> (Join-Path $output "build_$size.log")
    if ($LASTEXITCODE -ne 0) { throw "Build failed; see terrain_comparison/build_$size.log" }
}
try {
    foreach ($size in @(32, 16)) {
        $configuredSize = $size
        Build-ChunkSize $size
        $caseDirectory = Join-Path $output "chunk$size"
        New-Item -ItemType Directory -Force -Path $caseDirectory | Out-Null
        Push-Location -LiteralPath $caseDirectory
        try {
            $env:RETRODRIVE_TERRAIN_SELFCHECK = '1'
            & $client *> selfcheck.txt
            if ($LASTEXITCODE -ne 0) { throw "Terrain correctness checks failed for $size cells; see $caseDirectory/selfcheck.txt" }
            Remove-Item Env:RETRODRIVE_TERRAIN_SELFCHECK
            $env:RETRODRIVE_TERRAIN_MESH_BENCHMARK = '1'
            & $client *> benchmark.txt
            if ($LASTEXITCODE -ne 0) { throw "Mesh benchmark failed for $size cells; see $caseDirectory/benchmark.txt" }
            Remove-Item Env:RETRODRIVE_TERRAIN_MESH_BENCHMARK
            $rows = @(Import-Csv terrain_mesh_regions.csv)
            if ($rows.Count -ne 10 -or @($rows | Where-Object chunk_cells -ne $size).Count) { throw 'Incomplete mesh benchmark table' }
            $expectedChunks = if ($size -eq 16) { 8 } else { 1 }
            if (@($rows | Where-Object chunks -ne $expectedChunks).Count) { throw 'Chunk comparison did not cover matched world volumes' }
            Write-Output "PASS: $size-cell generation, geometry, seams, streaming, and benchmark"
            Get-Content selfcheck.txt
        } finally {
            Remove-Item Env:RETRODRIVE_TERRAIN_SELFCHECK -ErrorAction SilentlyContinue
            Remove-Item Env:RETRODRIVE_TERRAIN_MESH_BENCHMARK -ErrorAction SilentlyContinue
            Pop-Location
        }
    }
    $large = @(Import-Csv (Join-Path $output 'chunk32/terrain_mesh_regions.csv'))
    $small = @(Import-Csv (Join-Path $output 'chunk16/terrain_mesh_regions.csv'))
    $comparison = for ($index = 0; $index -lt $large.Count; $index++) {
        $a = $large[$index]; $b = $small[$index]
        if ($a.algorithm -ne $b.algorithm -or $a.lod -ne $b.lod -or $a.mixed -ne $b.mixed) { throw 'Benchmark region order mismatch' }
        [pscustomobject]@{
            algorithm = $a.algorithm; lod = $a.lod; mixed = $a.mixed
            region32_ms = $a.region_mean_ms; region16_ms = $b.region_mean_ms
            chunk32_ms = $a.chunk_mean_ms; chunk16_ms = $b.chunk_mean_ms
            triangles32 = $a.triangles; triangles16 = $b.triangles
        }
    }
    $comparison | Export-Csv -NoTypeInformation -LiteralPath (Join-Path $output 'comparison.csv')
    Write-Output "Comparison: $(Join-Path $output 'comparison.csv')"
} finally {
    foreach ($mode in $modes) { [Environment]::SetEnvironmentVariable($mode, $previous[$mode], 'Process') }
    if ($configuredSize -ne $originalSize) { Build-ChunkSize $originalSize }
}
