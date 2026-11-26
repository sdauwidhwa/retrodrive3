"""Exercise the actual combined/headless executables without opening a window."""
import argparse
import pathlib
import subprocess

parser = argparse.ArgumentParser()
parser.add_argument("--artifacts-directory", type=pathlib.Path, default=pathlib.Path(__file__).resolve().parents[1] / "build/reflection-game/artifacts/RelWithDebInfo")
options = parser.parse_args()
build = options.artifacts_directory.resolve()
suffix = ".exe" if (build / "client.exe").exists() else ""
cases = [
    (["--help"], 0),
    (["--build-id", "--path-logs", "utility-logs"], 0),
    (["--path-logs", "output", "--headless-simulate=0"], 0),
    (["--headless-simulate", "3", "--path-logs", "output", "--path-assets", "assets", "--path-shaders", "shaders", "--path-config", "config", "--path-saved-game", "slots"], 0),
    (["--load-game", "missing-slot", "--path-logs=output"], 1),

    (["--headless-server", "70000", "slot"], 1),
    (["--multiplayer-join", "127.0.0.1:0"], 1),
    (["--build-id", "--unknown"], 1),
    (["--headless-simulate", "3", "--build-id"], 1),
    (["--headless-server", "7777"], 1),
    (["--headless-server", "7777", "--path-logs", "output"], 1),
    (["--headless-simulate", "-1"], 1),
    (["--headless-simulate", "3junk"], 1),
    (["--path-logs", "--build-id"], 1),
    (["--help=1"], 1),
]
for index, (arguments, expected) in enumerate(cases):
    results = []
    for name in ("client", "server"):
        output = build / "test-output/launch_checks" / f"{index:02d}_{name}"
        output.mkdir(parents=True, exist_ok=True)
        actual_arguments = [str(output / a) if a in ("output", "utility-logs") else
                            "--path-logs=" + str(output / "output") if a == "--path-logs=output" else a
                            for a in arguments]
        result = subprocess.run([str(build / (name + suffix)), *actual_arguments], cwd=build,
                                text=True, capture_output=True, timeout=20)
        (output / "stdout.txt").write_text(result.stdout, encoding="utf-8")
        (output / "stderr.txt").write_text(result.stderr, encoding="utf-8")
        assert result.returncode == expected, (name, arguments, result.returncode, result.stderr)
        # Crash addresses/source offsets differ between targets; the actionable diagnostic must match.
        diagnostic = result.stderr.splitlines()[0] if result.stderr else ""
        results.append((result.returncode, result.stdout, diagnostic))
        if "--build-id" in arguments and expected == 0:
            assert not (output / "utility-logs").exists(), "build-ID query created logging state"
    assert results[0] == results[1], (arguments, results)
import tempfile
for name in ("client", "server"):
    with tempfile.TemporaryDirectory() as directory:
        slot = str(pathlib.Path(directory) / "world")
        cmd = [str(build / (name + suffix)), "--create-saved-game", slot, "--path-logs", directory]
        subprocess.run(cmd, check=True, capture_output=True)
        assert (pathlib.Path(slot) / "terrain.bin").is_file()
        assert subprocess.run(cmd, capture_output=True).returncode != 0
        subprocess.run([str(build / ("server" + suffix)), "--load-game", slot, "--path-logs", directory], check=True, capture_output=True)
print(f"PASS: {len(cases)} client/headless argument cases have matching output, errors, and exit status")
