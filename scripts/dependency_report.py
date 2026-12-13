"""Measure cross-component symbol dependencies in the configured reflection build."""

import csv
import json
import subprocess
from collections import defaultdict
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build" / "reflection-game"


def component(file):
    parts = file.parts
    depth = 2 if parts[0] == "target-client" else 1
    return "/".join(parts[:depth]) if len(parts) > depth else parts[0]


def reachable(start, graph):
    seen = {start}
    pending = [start]
    while pending:
        for neighbor in graph[pending.pop()] - seen:
            seen.add(neighbor)
            pending.append(neighbor)
    return seen


def analyze(target, commands):
    dest = BUILD / "dependencies" / target
    dest.mkdir(parents=True, exist_ok=True)
    selected = []
    definitions = defaultdict(set)
    references = defaultdict(set)
    targets = [target, "retrodrive_audio"] if target == "client" else [target]
    object_dirs = [BUILD / "CMakeFiles" / f"{name}.dir" for name in targets]
    for command in commands:
        directory = Path(command["directory"])
        obj = directory / command["output"]
        source = directory / command["file"]
        if not (source.is_relative_to(ROOT / "src")
                and any(obj.is_relative_to(folder) for folder in object_dirs)):
            continue
        selected.append(command)
        file = source.relative_to(ROOT / "src")
        symbols = subprocess.check_output(
            ["llvm-nm", "--extern-only", "--format=posix", obj],
            encoding="utf-8", errors="replace",
        )
        for line in symbols.splitlines():
            name, kind, *_ = line.rsplit(maxsplit=3)
            if kind == "U":
                references[name].add(file)
            elif kind in {"T", "B", "D", "R", "W", "V"}:
                definitions[name].add(file)
    if not selected:
        raise SystemExit(f"No first-party compile commands found for {target}")
    (dest / "compile_commands.json").write_text(json.dumps(selected, indent=2), encoding="utf-8")

    graph = defaultdict(set)
    counts = defaultdict(int)
    with (dest / "references.csv").open("w", newline="", encoding="utf-8") as stream:
        writer = csv.writer(stream)
        writer.writerow(["consumer", "provider", "linker_symbol"])
        for symbol, users in sorted(references.items()):
            owners = definitions.get(symbol, set())
            if len(owners) != 1:
                continue
            owner = next(iter(owners))
            for user in sorted(users):
                a, b = component(user), component(owner)
                if a != b:
                    writer.writerow([user.as_posix(), owner.as_posix(), symbol])
                    graph[a].add(b)
                    counts[a, b] += 1

    with (dest / "components.csv").open("w", newline="", encoding="utf-8") as stream:
        writer = csv.writer(stream)
        writer.writerow(["consumer", "provider", "file_symbol_references"])
        for (a, b), count in sorted(counts.items(), key=lambda item: (-item[1], item[0])):
            writer.writerow([a, b, count])

    paths = {node: reachable(node, graph) for node in sorted(set(graph).union(*graph.values()))}
    groups = {tuple(sorted(b for b in nodes if a in paths[b])) for a, nodes in paths.items()}
    print(f"{target}: {len(selected)} translation units, {len(counts)} component edges")
    cycles = sorted(group for group in groups if len(group) > 1)
    print(f"  Cyclic component groups: {len(cycles)}")
    for group in cycles:
        print("  Mutually reachable components: " + ", ".join(group))
    print(f"  Reports and compilation database: {dest}")


if __name__ == "__main__":
    subprocess.run(["cmake", "--build", "--preset", "reflection", "--target", "client", "server"],
                   cwd=ROOT, check=True)
    database = json.loads((BUILD / "compile_commands.json").read_text(encoding="utf-8"))
    for profile in ("client", "server"):
        analyze(profile, database)
