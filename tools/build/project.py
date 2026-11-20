"""Discover path-tagged sources and generate CMake inputs and a shared content identity."""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path, PurePosixPath


PLATFORMS = frozenset({"windows", "linux", "macos"})
BUILD_TYPES = frozenset({"debug", "release", "relwithdebinfo", "minsizerel"})
SOURCE_SUFFIXES = frozenset({".cpp", ".cc", ".cxx"})
IDENTITY_SUFFIXES = SOURCE_SUFFIXES | {".h", ".hpp", ".hh", ".hxx", ".inc", ".hlsl"}
CHUNK_CELLS = 32

# Tags are capabilities, not exclusive binary names: the combined client contains headless logic.
PROFILES = {
    "client": frozenset({"runtime", "headless", "client"}),
    "server": frozenset({"runtime", "headless"}),
    "retrodrive_tests": frozenset({"headless", "test"}),
    "retrodrive_client_tests": frozenset({"headless", "client", "test"}),
}
TARGET_TAGS = frozenset().union(*PROFILES.values())


@dataclass(frozen=True)
class Tags:
    target: frozenset[str] = frozenset()
    platform: frozenset[str] = frozenset()
    build_type: frozenset[str] = frozenset()


def segment_tag(segment: str) -> tuple[str, str] | None:
    segment = segment.casefold()
    if segment.startswith("target-"):
        value = segment.removeprefix("target-")
        if value not in TARGET_TAGS:
            raise ValueError(f"Unknown target tag: {segment}")
        return "target", value
    if segment in PLATFORMS:
        return "platform", segment
    if segment in BUILD_TYPES:
        return "build_type", segment
    return None


def path_tags(path: str | PurePosixPath, *, directory: bool = False) -> Tags:
    path = PurePosixPath(str(path).replace("\\", "/"))
    groups: dict[str, set[str]] = {"target": set(), "platform": set(), "build_type": set()}
    for part in path.parts if directory else path.parts[:-1]:
        tag = segment_tag(part)
        if tag:
            groups[tag[0]].add(tag[1])
    for group in ("platform", "build_type"):
        if len(groups[group]) > 1:
            raise ValueError(f"Conflicting {group} tags in {path}: {sorted(groups[group])}")
    if not any(groups["target"] <= capabilities for capabilities in PROFILES.values()):
        raise ValueError(f"No target profile satisfies the tags in {path}")
    return Tags(**{group: frozenset(values) for group, values in groups.items()})


def matches(tags: Tags, capabilities: frozenset[str], platform: str, configuration: str) -> bool:
    # Missing groups are unrestricted. Every tag present must match its own group.
    return (tags.target <= capabilities
            and tags.platform <= {platform.casefold()}
            and tags.build_type <= {configuration.casefold()})


def discover(root: Path) -> list[Path]:
    return sorted((path for tree in (root / "src", root / "tests") if tree.exists()
                   for path in tree.rglob("*") if path.is_file() and path.suffix in IDENTITY_SUFFIXES),
                  key=lambda path: path.relative_to(root).as_posix())


def identity_files(root: Path) -> list[Path]:
    # Cover production code for ALL platforms/configurations, not just this executable's files.
    files = [path for path in discover(root) if "test" not in path_tags(path.relative_to(root).as_posix()).target]
    files.extend(path for path in (root / "cmake").rglob("*") if path.is_file() and path.suffix in {".cmake", ".in"})
    files.extend(path for path in (root / "tools" / "build").rglob("*.py") if path.is_file())
    files.append(root / "CMakeLists.txt")
    return sorted(set(files), key=lambda path: path.relative_to(root).as_posix())


def build_identity(root: Path) -> tuple[str, list[str]]:
    files = identity_files(root)
    manifest = f"retrodrive-world-v1\nchunk_cells={CHUNK_CELLS}\n"
    for path in files:
        digest = hashlib.sha256(path.read_bytes().replace(b"\r\n", b"\n")).hexdigest()
        manifest += f"{path.relative_to(root).as_posix()}:{digest}\n"
    return hashlib.sha256(manifest.encode("utf-8")).hexdigest(), [path.relative_to(root).as_posix() for path in files]


def include_directories(root: Path) -> list[Path]:
    # Leading tag folders act as include roots, preserving logical includes such as graphics/...
    result = [root / "src", root / "tests"]
    for tree in result.copy():
        if tree.exists():
            result.extend(path for path in tree.rglob("*") if path.is_dir() and segment_tag(path.name))
    return sorted(set(result), key=lambda path: (-len(path.relative_to(root).parts), path.as_posix()))


def cmake_quote(value: str) -> str:
    # Bracket arguments preserve spaces, quotes, dollar signs, and backslashes verbatim.
    delimiter = "="
    while f"]{delimiter}]" in value:
        delimiter += "="
    value = value.replace(";", "\\;")
    return f"[{delimiter}[{value}]{delimiter}]"


def write_if_changed(path: Path, content: str) -> None:
    data = content.encode("utf-8")
    if not path.exists() or path.read_bytes() != data:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)


def conditional_path(path: Path, accepted: list[str], configurations: list[str]) -> str:
    if accepted == configurations:
        return path.as_posix()
    configs = ",".join(accepted)
    return f"$<$<CONFIG:{configs}>:{path.as_posix()}>"


def generate(root: Path, output: Path, system: str, configurations: list[str]) -> dict:
    root, output = root.resolve(), output.resolve()
    platform = {"windows": "windows", "linux": "linux", "darwin": "macos", "macos": "macos"}.get(system.casefold())
    if platform is None:
        raise ValueError(f"Unsupported target platform: {system}")
    configurations = list(dict.fromkeys(configurations))
    if not configurations:
        configurations = [""]
    sources = discover(root)
    directories = include_directories(root)
    report = {"platform": platform, "configurations": configurations, "profiles": {}}
    cmake = ["# Generated by tools/build/project.py; do not edit."]
    for name, capabilities in PROFILES.items():
        selected = {configuration: [] for configuration in configurations}
        source_paths = []
        for path in sources:
            if path.suffix not in SOURCE_SUFFIXES:
                continue
            relative = path.relative_to(root).as_posix()
            tags = path_tags(relative)
            accepted = [configuration for configuration in configurations if matches(tags, capabilities, platform, configuration)]
            for configuration in accepted:
                selected[configuration].append(relative)
            if accepted:
                source_paths.append(conditional_path(path, accepted, configurations))
        includes = []
        for path in directories:
            tags = path_tags(path.relative_to(root).as_posix(), directory=True)
            accepted = [configuration for configuration in configurations if matches(tags, capabilities, platform, configuration)]
            if accepted:
                includes.append(conditional_path(path, accepted, configurations))
        includes.append(output.as_posix())
        report["profiles"][name] = {"tags": sorted(capabilities), "sources": selected}
        cmake.extend([f"set(RETRODRIVE_SOURCES_{name}", *(f"  {cmake_quote(value)}" for value in source_paths), ")",
                      f"set(RETRODRIVE_INCLUDES_{name}", *(f"  {cmake_quote(value)}" for value in includes), ")",
                      f"set(RETRODRIVE_CLIENT_{name} {int('client' in capabilities)})",
                      f"set(RETRODRIVE_TESTS_{name} {int('test' in capabilities)})"])
    write_if_changed(output / "sources.cmake", "\n".join(cmake) + "\n")
    write_if_changed(output / "project.json", json.dumps(report, indent=2) + "\n")
    return report


def generate_identity(root: Path, output: Path) -> dict:
    root, output = root.resolve(), output.resolve()
    identity, inputs = build_identity(root)
    header = f'''#pragma once
#include <cstdint>
#include <string_view>
namespace build_identity {{
inline constexpr std::string_view id = "{identity}";
inline constexpr uint32_t chunk_cells = {CHUNK_CELLS};
}}
'''
    write_if_changed(output / "build_identity.hpp", header)
    report = {"build_id": identity, "identity_files": inputs}
    write_if_changed(output / "identity.json", json.dumps(report, indent=2) + "\n")
    return report


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--system", help="Target CMAKE_SYSTEM_NAME, not the Python host OS")
    parser.add_argument("--identity-only", action="store_true", help="Generate the build-time identity header and manifest")
    parser.add_argument("--configurations", default="", help="Semicolon-separated CMake configurations")
    parser.add_argument("--build-type", default="", help="Single-config CMAKE_BUILD_TYPE")
    parser.add_argument("--obsolete-chunk-cells", default="")
    args = parser.parse_args()
    if args.obsolete_chunk_cells not in {"", str(CHUNK_CELLS)}:
        parser.error("Chunk size is fixed at 32 cells; remove RETRODRIVE_TERRAIN_CHUNK_CELLS from the CMake cache")
    if args.identity_only:
        report = generate_identity(args.root, args.output)
        print(f"RetroDrive build ID: {report['build_id']}")
    else:
        if not args.system:
            parser.error("--system is required for source discovery")
        configurations = args.configurations.split(";") if args.configurations else [args.build_type]
        report = generate(args.root, args.output, args.system, configurations)
        print(f"RetroDrive source profiles: {', '.join(report['profiles'])}")


if __name__ == "__main__":
    main()
