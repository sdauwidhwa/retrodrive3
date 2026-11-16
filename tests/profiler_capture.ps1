param([string]$ClientPath = (Join-Path $PSScriptRoot '../build/artifacts/retrodrive_client_tests.exe'))

$ErrorActionPreference = 'Stop'
$client = (Resolve-Path -LiteralPath $ClientPath).Path
if ((Split-Path -Leaf $client) -eq 'client.exe') { throw 'Tests are excluded from client.exe; use build/artifacts/retrodrive_client_tests.exe.' }
$testDirectory = Join-Path (Split-Path -Parent $client) 'test-output/profiler_checks'
New-Item -ItemType Directory -Force -Path $testDirectory | Out-Null
$previousMode = $env:RETRODRIVE_PROFILE_SELFCHECK
$previousTimelineMode = $env:RETRODRIVE_PROFILE_TIMELINE_SELFCHECK
Push-Location -LiteralPath (Split-Path -Parent $client)
try {
    $paths = @('--output-directory', $testDirectory, '--path-logs', (Join-Path $PSScriptRoot '../logs/profiler-checks'))
    $env:RETRODRIVE_PROFILE_SELFCHECK = '1'
    & $client --profiler @paths
    if ($LASTEXITCODE -ne 0) { throw "Profiler self-check exited with $LASTEXITCODE" }
    $cases = @(Import-Csv (Join-Path $testDirectory 'perf_selfcheck/manifest.csv'))
    foreach ($case in $cases) {
        $trace = Get-Content -LiteralPath $case.trace -Raw | ConvertFrom-Json
        if ($trace.capture.event_count -ne [int]$case.events -or $trace.capture.dropped_events -ne [int]$case.dropped) {
            throw 'Manifest/JSON counts mismatch'
        }
        foreach ($path in @($case.table, $case.thread_table)) {
            $rows = @(Import-Csv -LiteralPath $path)
            for ($index = 1; $index -lt $rows.Count; $index++) {
                if ([double]$rows[$index - 1].self_ms -lt [double]$rows[$index].self_ms) {
                    throw 'CSV is not sorted by self time'
                }
            }
        }
        $combined = @(Import-Csv -LiteralPath $case.table)
        $individual = @(Import-Csv -LiteralPath $case.thread_table)
        $combinedTime = ($combined | Measure-Object self_ms -Sum).Sum
        $individualTime = ($individual | Measure-Object self_ms -Sum).Sum
        if ([math]::Abs($combinedTime - $individualTime) -gt 0.00001) { throw 'Combined/per-thread totals differ' }
    }

    $normal = $cases | Where-Object case -eq normal
    $trace = Get-Content -LiteralPath $normal.trace -Raw | ConvertFrom-Json
    $events = @($trace.traceEvents | Where-Object ph -eq X)
    $root = @($events | Where-Object name -eq root)[0]
    foreach ($event in @($events | Where-Object pid -eq 0)) {
        $children = @($events | Where-Object {
            $_.pid -eq 0 -and $_.tid -eq $event.tid -and $_.args.parent_scope_id -eq $event.args.scope_id
        })
        $childDuration = ($children | Measure-Object dur -Sum).Sum
        if ([math]::Abs($event.dur - $event.args.self_us - $childDuration) -gt 0.02) {
            throw 'Self time does not exclude immediate marked children'
        }
        if ($event.args.execution -eq 'frame' -and $event.args.frame_id -ne $event.args.unit_id) {
            throw 'Frame context has an invalid unit id'
        }
    }
    $expected = 'quote" slash\ newline' + "`n tab`t control" + [char]1
    $quoted = @($events | Where-Object { $_.name -ceq $expected -and $_.args.path -ceq ('root / ' + $expected) })
    if ($quoted.Count -ne 2) { throw 'Names/path did not round-trip or unmarked helper leaked into path' }
    if ($quoted[0].args.lod -ne 3 -or $quoted[0].args.chunk_x -ne 1 -or $quoted[0].args.revision -ne 42) {
        throw 'Nested scopes did not inherit chunk metadata'
    }
    $rows = @(Import-Csv -LiteralPath $normal.table)
    $quotedRow = @($rows | Where-Object path -ceq ('root / ' + $expected))
    if ($quotedRow.Count -ne 1 -or [int]$quotedRow[0].calls -ne 2) { throw 'Repeated marked path was not accumulated' }
    $aliases = @($rows | Where-Object path -ceq ('root / alias_parent / ' + $expected))
    if ($aliases.Count -ne 2 -or [int]$aliases[0].calls -ne 1 -or [int]$aliases[1].calls -ne 1) {
        throw 'Same-named paths from different source locations were combined'
    }
    $shared = @($rows | Where-Object path -eq shared_path)
    if ($shared.Count -ne 1 -or [int]$shared[0].calls -ne 2 -or [int]$shared[0].thread_count -ne 2) {
        throw 'Shared marked path was not accumulated across threads'
    }
    $threadRows = @(Import-Csv -LiteralPath $normal.thread_table | Where-Object path -eq shared_path)
    if ($threadRows.Count -ne 2) { throw 'Per-thread table lost individual workers' }
    $queued = @($trace.traceEvents | Where-Object { $_.name -eq 'queued_task' -and $_.ph -eq 'b' })
    $queueEnd = @($trace.traceEvents | Where-Object { $_.name -eq 'queued_task' -and $_.ph -eq 'e' })
    $task = @($events | Where-Object name -eq queued_task)
    if ($queued.Count -ne 1 -or $queueEnd[0].ts - $queued[0].ts -lt 1000 -or
        $task[0].args.execution -ne 'async_task' -or $task[0].args.origin_unit_id -ne $root.args.unit_id -or
        $task[0].args.parent_scope_id -ne 0) { throw 'Task queue timing or causal context failed' }
    $taskChild = @($events | Where-Object name -eq task_child)[0]
    if ($taskChild.args.task_id -ne $taskChild.args.unit_id -or $taskChild.args.task_id -ne $task[0].args.task_id) {
        throw 'Nested task scopes did not retain the task identity'
    }
    if (@($events | Where-Object name -eq 'gpu:test')[0].pid -ne 1 -or
        @($events | Where-Object name -eq stale_gpu).Count -ne 0) { throw 'GPU lane/session isolation failed' }
    if (@($trace.traceEvents | Where-Object name -like 'disabled_*').Count -ne 0) { throw 'Disabled scopes leaked into output' }
    foreach ($case in @($cases | Where-Object case -like 'boundary_*')) {
        $boundary = Get-Content -LiteralPath $case.trace -Raw | ConvertFrom-Json
        $span = @($boundary.traceEvents | Where-Object name -eq spanning_worker)[0]
        if (-not $span.args.clipped_start -or -not $span.args.clipped_end -or $span.ts -ne 0 -or
            [math]::Abs($span.dur - $boundary.capture.duration_us) -gt 0.01) {
            throw 'Open scope was not clipped to global capture boundaries'
        }
    }
    $overflow = $cases | Where-Object case -eq overflow
    foreach ($row in @(Import-Csv -LiteralPath $overflow.table)) {
        if ($row.truncated -ne 'true') { throw 'Partial aggregate was not labeled' }
    }
    $env:RETRODRIVE_PROFILE_TIMELINE_SELFCHECK = '1'
    & $client --timeline @paths
    if ($LASTEXITCODE -ne 0) { throw "Native timeline self-check exited with $LASTEXITCODE" }
    Write-Output 'PASS: capture controls, serialization, snapshots, native timeline navigation, clipping, modal input, and UI batches.'
} finally {
    if ($null -eq $previousMode) {
        Remove-Item Env:RETRODRIVE_PROFILE_SELFCHECK -ErrorAction SilentlyContinue
    } else {
        $env:RETRODRIVE_PROFILE_SELFCHECK = $previousMode
    }
    if ($null -eq $previousTimelineMode) {
        Remove-Item Env:RETRODRIVE_PROFILE_TIMELINE_SELFCHECK -ErrorAction SilentlyContinue
    } else {
        $env:RETRODRIVE_PROFILE_TIMELINE_SELFCHECK = $previousTimelineMode
    }
    Pop-Location
}
