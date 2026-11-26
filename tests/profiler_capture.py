"""Run display-free profiler checks and validate their JSON/CSV reports."""
from __future__ import annotations

import argparse
import csv
import json
import os
from pathlib import Path
import subprocess


def require(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def read_csv(path: Path) -> list[dict[str, str]]:
    with path.open(encoding="utf-8-sig", newline="") as stream:
        return list(csv.DictReader(stream))


def validate_reports(output: Path, working_directory: Path) -> None:
    def report_path(value: str) -> Path:
        path = Path(value)
        return path if path.is_absolute() else working_directory / path

    def read_trace(case: dict[str, str]) -> dict:
        return json.loads(report_path(case["trace"]).read_text(encoding="utf-8-sig"))

    cases = read_csv(output / "perf_selfcheck/manifest.csv")
    for case in cases:
        trace = read_trace(case)
        require(trace["capture"]["event_count"] == int(case["events"])
                and trace["capture"]["dropped_events"] == int(case["dropped"]),
                "Manifest/JSON counts mismatch")
        for column in ("table", "thread_table"):
            rows = read_csv(report_path(case[column]))
            require(all(float(previous["self_ms"]) >= float(current["self_ms"])
                        for previous, current in zip(rows, rows[1:])),
                    "CSV is not sorted by self time")
        combined = read_csv(report_path(case["table"]))
        individual = read_csv(report_path(case["thread_table"]))
        require(abs(sum(float(row["self_ms"]) for row in combined)
                    - sum(float(row["self_ms"]) for row in individual)) <= 0.00001,
                "Combined/per-thread totals differ")

    normal = next(case for case in cases if case["case"] == "normal")
    trace = read_trace(normal)
    events = [event for event in trace["traceEvents"] if event["ph"] == "X"]
    root = next(event for event in events if event["name"] == "root")
    for event in events:
        if event["pid"] != 0:
            continue
        children = [child for child in events if child["pid"] == 0
                    and child["tid"] == event["tid"]
                    and child["args"]["parent_scope_id"] == event["args"]["scope_id"]]
        require(abs(event["dur"] - event["args"]["self_us"]
                    - sum(child["dur"] for child in children)) <= 0.02,
                "Self time does not exclude immediate marked children")
        require(event["args"]["execution"] != "frame"
                or event["args"]["frame_id"] == event["args"]["unit_id"],
                "Frame context has an invalid unit id")

    expected = 'quote" slash\\ newline\n tab\t control\x01'
    quoted = [event for event in events if event["name"] == expected
              and event["args"]["path"] == "root / " + expected]
    require(len(quoted) == 2, "Names/path did not round-trip or unmarked helper leaked into path")
    require(quoted[0]["args"]["lod"] == 3 and quoted[0]["args"]["chunk_x"] == 1
            and quoted[0]["args"]["revision"] == 42,
            "Nested scopes did not inherit chunk metadata")
    rows = read_csv(report_path(normal["table"]))
    quoted_rows = [row for row in rows if row["path"] == "root / " + expected]
    require(len(quoted_rows) == 1 and int(quoted_rows[0]["calls"]) == 2,
            "Repeated marked path was not accumulated")
    aliases = [row for row in rows if row["path"] == "root / alias_parent / " + expected]
    require(len(aliases) == 2 and all(int(row["calls"]) == 1 for row in aliases),
            "Same-named paths from different source locations were combined")
    shared = [row for row in rows if row["path"] == "shared_path"]
    require(len(shared) == 1 and int(shared[0]["calls"]) == 2 and int(shared[0]["thread_count"]) == 2,
            "Shared marked path was not accumulated across threads")
    thread_rows = read_csv(report_path(normal["thread_table"]))
    require(sum(row["path"] == "shared_path" for row in thread_rows) == 2,
            "Per-thread table lost individual workers")

    queued = [event for event in trace["traceEvents"] if event["name"] == "queued_task" and event["ph"] == "b"]
    queue_end = [event for event in trace["traceEvents"] if event["name"] == "queued_task" and event["ph"] == "e"]
    tasks = [event for event in events if event["name"] == "queued_task"]
    require(len(queued) == len(queue_end) == len(tasks) == 1,
            "Task queue timing or causal context failed")
    task = tasks[0]
    require(queue_end[0]["ts"] - queued[0]["ts"] >= 1000
            and task["args"]["execution"] == "async_task"
            and task["args"]["origin_unit_id"] == root["args"]["unit_id"]
            and task["args"]["parent_scope_id"] == 0,
            "Task queue timing or causal context failed")
    task_child = next(event for event in events if event["name"] == "task_child")
    require(task_child["args"]["task_id"] == task_child["args"]["unit_id"] == task["args"]["task_id"],
            "Nested task scopes did not retain the task identity")
    require(next(event for event in events if event["name"] == "gpu:test")["pid"] == 1
            and not any(event["name"] == "stale_gpu" for event in events),
            "GPU lane/session isolation failed")
    require(not any(event["name"].startswith("disabled_") for event in trace["traceEvents"]),
            "Disabled scopes leaked into output")
    for case in cases:
        if not case["case"].startswith("boundary_"):
            continue
        boundary = read_trace(case)
        span = next(event for event in boundary["traceEvents"] if event["name"] == "spanning_worker")
        require(span["args"]["clipped_start"] and span["args"]["clipped_end"] and span["ts"] == 0
                and abs(span["dur"] - boundary["capture"]["duration_us"]) <= 0.01,
                "Open scope was not clipped to global capture boundaries")
    overflow = next(case for case in cases if case["case"] == "overflow")
    require(all(row["truncated"].lower() == "true" for row in read_csv(report_path(overflow["table"]))),
            "Partial aggregate was not labeled")


def main() -> None:
    workspace = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--client-path", type=Path, default=workspace / "build/reflection-game/artifacts/RelWithDebInfo"
                        / ("retrodrive_client_tests.exe" if os.name == "nt" else "retrodrive_client_tests"))
    args = parser.parse_args()
    client = args.client_path.resolve(strict=True)
    if client.name.lower() in {"client", "client.exe"}:
        parser.error("Tests are excluded from the production client; use retrodrive_client_tests.")
    output = client.parent / "test-output/profiler_checks"
    output.mkdir(parents=True, exist_ok=True)
    paths = ["--output-directory", str(output), "--path-logs", str(workspace / "logs/profiler-checks")]
    environment = os.environ.copy()
    environment["RETRODRIVE_PROFILE_SELFCHECK"] = "1"
    subprocess.run([str(client), "--profiler", *paths], cwd=client.parent, env=environment, check=True)
    validate_reports(output, client.parent)
    environment["RETRODRIVE_PROFILE_TIMELINE_SELFCHECK"] = "1"
    subprocess.run([str(client), "--timeline", *paths], cwd=client.parent, env=environment, check=True)
    print("PASS: capture controls, serialization, snapshots, native timeline navigation, clipping, modal input, and UI batches.")


if __name__ == "__main__":
    main()
