"""Package the two tested executables, their staged libraries, the game content of the checkout and the WebAssembly compiler,
and beside it the secret symbols archive that names the frames of crash reports from that package."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import uuid
import zipfile

# (checkout directory, pattern, package directory); the build stages none of these.
CONTENT = [
    ("src/target-client/graphics/shaders", "*.hlsl", "shaders"),
    ("assets", "Unifont_Full_Map.png", "assets"),
    ("assets/deposits", "*.gltf", "assets/deposits"),
    ("data", "*/*.json", "data"),
    ("sdk", "include/*.h", "sdk"),
    ("sdk", "examples/*.cpp", "sdk"),
]
# The reflection compiler's WebAssembly tools, so players can compile scripts without installing anything.
COMPILER_TOOLS = ("clang", "wasm-ld")
# On Windows the tools need the Visual C++ runtime beside them, as the game does.
WINDOWS_RUNTIME_PREFIXES = ("msvcp", "vcruntime", "concrt", "ucrtbase", "api-ms-win-")


def output(*cmd):
    return subprocess.check_output(cmd, text=True).strip()


def digest(path):
    result = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            result.update(block)
    return result.hexdigest()


def split_debug_info(executable, directory, parser):
    """Linux: the stripped executable players get, and its debug info for the symbols archive."""
    objcopy = shutil.which("llvm-objcopy") or shutil.which("objcopy")
    if not objcopy:
        parser.error("splitting Linux debug info needs objcopy (binutils) or llvm-objcopy")
    debug = directory / (executable.name + ".debug")
    stripped = directory / executable.name
    subprocess.run([objcopy, "--only-keep-debug", executable, debug], check=True)
    subprocess.run([objcopy, "--strip-all", f"--add-gnu-debuglink={debug.name}", executable, stripped],
                   check=True, cwd=directory)
    shutil.copymode(executable, stripped)
    return stripped, debug


def publish(archive, files, manifest, parser):
    manifest = {**manifest, "sha256": {key: digest(file) for key, file in sorted(files.items())}}
    # Stage in the release directory so the published hard link inherits its normal access rights.
    staged = archive.parent / f".{archive.stem}-{uuid.uuid4().hex}.tmp"
    package = zipfile.ZipFile(staged, "x", compression=zipfile.ZIP_DEFLATED)
    try:
        with package:
            for key, file in sorted(files.items()):
                package.write(file, key)
            package.writestr("manifest.json", json.dumps(manifest, indent=2) + "\n")
        try:
            os.link(staged, archive)
        except FileExistsError:
            with zipfile.ZipFile(archive) as existing:
                if json.loads(existing.read("manifest.json")) != manifest:
                    parser.error(f"{archive.name} already names a different package; choose a new candidate name")
    finally:
        staged.unlink()
    print(f"{archive}\nSHA-256 {digest(archive)}")


def compiler_files(compiler, resources, parser):
    bin_dir = compiler.parent
    suffix = compiler.suffix
    files = {}
    for tool in COMPILER_TOOLS:
        path = bin_dir / (tool + suffix)
        if not path.is_file():
            parser.error(f"{path} is missing; run scripts/build_reflection_toolchain.py")
        files[f"compiler/bin/{tool}{suffix}"] = path
    resource_dir = Path(output(compiler, "-print-resource-dir"))
    headers = resource_dir / "include"
    prefix = resource_dir.relative_to(bin_dir.parent).as_posix()
    files.update({f"compiler/{prefix}/include/{file.relative_to(headers).as_posix()}": file
                  for file in sorted(headers.rglob("*")) if file.is_file()})
    files.update({f"compiler/bin/{file.name}": file for file in resources
                  if file.name.lower().startswith(WINDOWS_RUNTIME_PREFIXES)})
    return files


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("root", "client", "server", "compiler", "output"):
        parser.add_argument("--" + arg, type=Path, required=True)
    for arg in ("config", "system", "arch", "name"):
        parser.add_argument("--" + arg, required=True)
    parser.add_argument("--resources", type=Path, nargs="*", required=True)
    parser.add_argument("--licenses", nargs="+", required=True, metavar="NAME=FILE")
    args = parser.parse_args()
    build_id = output(args.client, "build-id")
    if not re.fullmatch("[0-9a-f]{64}", build_id) or output(args.server, "build-id") != build_id:
        parser.error("client and server must have the same game version")
    name = args.name or f"retrodrive-internal-{build_id[:12]}"
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]*", name):
        parser.error("use a filename-safe release name")
    root = args.root
    repo = ["git", "-C", root]
    manifest = {
        "game_version": build_id, "git_commit": output(*repo, "rev-parse", "HEAD"),
        "working_tree_modified": bool(output(*repo, "status", "--porcelain")),
        "compiler_version": output(args.compiler, "--version").splitlines()[0],
        "compiler_sha256": digest(args.compiler), "reflection_pin": output(*repo, "rev-parse", "HEAD:llvm-reflection"),
        "configuration": args.config, "target_os": args.system, "architecture": args.arch,
    }
    # Header-only updates in the fork may leave the installed driver reporting an older revision.
    # Record both sources of provenance; never label the binary with the submodule SHA as its own.
    resources = Path(output(args.compiler, "-print-resource-dir")) / "include/clang_reflection.hpp"
    if resources.exists():
        manifest["reflection_header_sha256"] = digest(resources)
        if digest(root / "llvm-reflection/clang/lib/Headers/clang_reflection.hpp") != digest(resources):
            parser.error("installed reflection header differs from the source checkout")
        if output("git", "-C", root / "llvm-reflection", "rev-parse", "HEAD") != manifest["reflection_pin"]:
            parser.error("reflection source checkout differs from the game's pin")
        if manifest["reflection_pin"] not in manifest["compiler_version"]:
            match = re.search(r"\b([0-9a-f]{40})\b", manifest["compiler_version"])
            if not match:
                parser.error("compiler revision unavailable; bootstrap the pinned compiler")
            changed = output("git", "-C", root / "llvm-reflection", "diff", "--name-only",
                             match[1], manifest["reflection_pin"]).splitlines()
            if any(path != "clang/lib/Headers/clang_reflection.hpp" and
                   not path.startswith(("clang/test/", "clang/docs/")) for path in changed):
                parser.error("compiler implementation differs from pin; bootstrap the pinned compiler")
    files = {file.relative_to(args.client.parent).as_posix(): file
             for file in (args.client, args.server, *args.resources)}
    files.update(compiler_files(args.compiler, args.resources, parser))
    for entry in args.licenses:
        library, _, path = entry.partition("=")
        license_file = Path(path)
        if not library or not license_file.is_file():
            parser.error(f"license {entry} is not a file")
        files[f"licenses/{library}/{license_file.name}"] = license_file
    for source, pattern, destination in CONTENT:
        matches = sorted((root / source).glob(pattern))
        if not matches:
            parser.error(f"no {pattern} in {source}")
        files.update({f"{destination}/{file.relative_to(root / source).as_posix()}": file for file in matches})
    args.output.mkdir(parents=True, exist_ok=True)
    symbols = {}
    with tempfile.TemporaryDirectory(dir=args.output, prefix=".split-") as split_directory:
        for executable in (args.client, args.server):
            key = executable.relative_to(args.client.parent).as_posix()
            if args.system == "Windows":
                pdb = executable.with_suffix(".pdb")
                if not pdb.is_file():
                    parser.error(f"{pdb} is missing")
                symbols.update({key: executable, pdb.name: pdb})
            else:
                files[key], symbols[executable.name + ".debug"] = split_debug_info(executable, Path(split_directory), parser)
        publish(args.output / (name + ".zip"), files, manifest, parser)
        publish(args.output / (name + "-symbols.zip"), symbols,
                {"game_version": build_id, "git_commit": manifest["git_commit"]}, parser)


if __name__ == "__main__":
    main()
