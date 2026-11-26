"""Build and run terrain correctness checks and the CPU mesh benchmark."""
from __future__ import annotations

import argparse
import csv
import os
from pathlib import Path
import subprocess


def validate_benchmark(path: Path) -> None:
    with path.open(encoding="utf-8-sig", newline="") as stream:
        rows = list(csv.DictReader(stream))
    if len(rows) != 10 or any(row["chunk_cells"] != "32" or row["chunks"] != "1" for row in rows):
        raise RuntimeError("Incomplete terrain benchmark table")


def main() -> None:
    workspace = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-directory", type=Path, default=workspace / "build/reflection-game")
    parser.add_argument("--config", default="RelWithDebInfo")
    args = parser.parse_args()
    build = args.build_directory.resolve(strict=True)
    artifacts = build / "artifacts" / args.config
    output = artifacts / "test-output/terrain_performance"
    output.mkdir(parents=True, exist_ok=True)

    def run(arguments: list[str], log_name: str, description: str, *, environment: dict[str, str] | None = None) -> None:
        log_path = output / log_name
        with log_path.open("wb") as log:
            result = subprocess.run(arguments, cwd=artifacts, env=environment, stdout=log, stderr=subprocess.STDOUT)
        if result.returncode:
            raise RuntimeError(f"{description} failed (exit {result.returncode}); see {log_path}")

    run(["cmake", "--build", str(build), "--config", args.config, "--target", "retrodrive_client_tests", "-j", "4"], "build.log", "Build")
    client = artifacts / ("retrodrive_client_tests.exe" if os.name == "nt" else "retrodrive_client_tests")
    environment = os.environ.copy()
    for mode in ("RETRODRIVE_TERRAIN_MESH_BENCHMARK", "RETRODRIVE_TERRAIN_SELFCHECK",
                 "RETRODRIVE_PROFILE_TERRAIN_SELFCHECK", "RETRODRIVE_PROFILE_SELFCHECK",
                 "RETRODRIVE_PROFILE_TIMELINE_SELFCHECK"):
        environment.pop(mode, None)
    paths = ["--path-logs", str(workspace / "logs/terrain-checks"), "--output-directory", str(output)]
    run([str(client), "--terrain", *paths], "selfcheck.txt", "Terrain correctness checks", environment=environment)
    run([str(client), "--mesh-benchmark", *paths], "benchmark.txt", "Mesh benchmark", environment=environment)
    validate_benchmark(output / "terrain_mesh_benchmark/terrain_mesh_regions.csv")
    print("PASS: terrain generation, geometry, seams, streaming, and mesh benchmark (32-cell world format)")
    print((output / "selfcheck.txt").read_text(encoding="utf-8"))
    print(f"Results: {output}")


if __name__ == "__main__":
    main()
