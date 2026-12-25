"""Build RetroDrive's reflection compiler, its WebAssembly target and linker, and editor tools with the system Clang."""

import argparse
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[1]
SUBMODULE = ROOT / "llvm-reflection"


def system_tool(name: str, cache: list[str], variable: str) -> str:
    path = shutil.which(name)
    if not path or Path(path).resolve().is_relative_to(SUBMODULE / "build"):
        raise SystemExit(f"Put the system LLVM installation on PATH to provide {name}.")
    # CMake resets the entire cache on a compiler change, even a case-only
    # change on Windows. Preserve the exact cached spelling when reusing it.
    for line in cache:
        if line.startswith(variable + ":"):
            cached = line.split("=", 1)[1]
            if Path(cached).is_file() and Path(cached).samefile(path):
                return f"-D{variable}={cached}"
            raise SystemExit(f"This build uses {variable}={cached}. Choose a fresh --build-dir for {path}.")
    driver = Path(path).resolve() if os.name == "nt" else Path(path).absolute()
    return f"-D{variable}={driver.as_posix()}"


# What the game build and the editor use, copied out of the Ninja tree. Its bin also holds lld's
# other linkers, and clang prefers linkers beside itself; that lld-link lacks libxml2 to merge the
# game's manifest, so the game must keep finding the system's.
TOOLCHAIN_TOOLS = ("clang", "clang++", "clang-scan-deps", "clangd", "wasm-ld",
                   "lldb", "lldb-dap", "lldb-server", "lldb-argdumper")


def install_toolchain(build_dir: Path, windows: bool) -> Path:
    toolchain = build_dir / "toolchain"
    suffix = ".exe" if windows else ""
    files = [Path("bin") / (tool + suffix) for tool in TOOLCHAIN_TOOLS]
    if windows:
        files.append(Path("bin/liblldb.dll"))
    else:
        files.extend(path.relative_to(build_dir) for path in sorted((build_dir / "lib").glob("liblldb.so*")))
    resource_dir = Path(subprocess.check_output([build_dir / "bin" / ("clang" + suffix), "-print-resource-dir"],
                                                text=True).strip()).resolve()
    files.extend(path.relative_to(build_dir) for path in sorted(resource_dir.rglob("*")) if path.is_file())
    for relative in files:
        source, destination = build_dir / relative, toolchain / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        if source.is_symlink():
            if not destination.is_symlink() or destination.readlink() != source.readlink():
                destination.unlink(missing_ok=True)
                destination.symlink_to(source.readlink())
            continue
        current = destination.stat() if destination.exists() else None
        if current and current.st_size == source.stat().st_size and current.st_mtime_ns == source.stat().st_mtime_ns:
            continue
        try:
            shutil.copy2(source, destination)
        except PermissionError:
            print(f"{destination} is in use, so it is still the previous build. "
                  "Stop the program using it and rerun this script.", flush=True)
    return toolchain / "bin"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=SUBMODULE, help="LLVM monorepo (default: ./llvm-reflection)")
    parser.add_argument("--build-dir", type=Path, help="LLVM Ninja build directory (default: <source>/build)")
    parser.add_argument("-j", "--jobs", type=int, help="parallel build jobs (default: CMake's environment or 8)")
    args = parser.parse_args()
    source = args.source.resolve()
    build_dir = args.build_dir.resolve() if args.build_dir else source / "build"
    if not (source / "clang/lib/Headers/clang_reflection.hpp").is_file():
        parser.error(f"{source} lacks clang_reflection.hpp. Run 'git submodule update --init -- llvm-reflection' "
                     "from the RetroDrive root or pass --source with the patched LLVM checkout.")
    if args.jobs is not None and args.jobs < 1:
        parser.error("--jobs must be positive")

    revision = subprocess.check_output(["git", "-C", source, "rev-parse", "HEAD"], text=True).strip()
    pin = subprocess.check_output(["git", "-C", ROOT, "rev-parse", "HEAD:llvm-reflection"], text=True).strip()
    if revision != pin:
        parser.error(f"Compiler source is at {revision}. RetroDrive pins {pin}.")
    windows = os.name == "nt"
    cache_file = build_dir / "CMakeCache.txt"
    cache = cache_file.read_text(encoding="utf-8").splitlines() if cache_file.exists() else []
    components = ["clang", "clang-resource-headers", "clang-scan-deps", "clangd", "lld",
                  "liblldb", "lldb", "lldb-argdumper", "lldb-server", "lldb-dap"]
    configure = [
        "cmake", "-S", source / "llvm", "-B", build_dir, "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        system_tool("clang-cl" if windows else "clang", cache, "CMAKE_C_COMPILER"),
        system_tool("clang-cl" if windows else "clang++", cache, "CMAKE_CXX_COMPILER"),
        "-DLLVM_ENABLE_PROJECTS=clang;clang-tools-extra;lld;lldb", "-DLLVM_TARGETS_TO_BUILD=host;WebAssembly",
        "-DLLVM_ENABLE_ASSERTIONS=OFF", "-DLLVM_APPEND_VC_REV=ON", f"-DLLVM_FORCE_VC_REVISION={revision}",
        f"-DLLVM_DISTRIBUTION_COMPONENTS={';'.join(components)}",
    ]
    if windows:
        configure.extend(["-DLLVM_USE_LINKER=lld", system_tool("llvm-rc", cache, "CMAKE_RC_COMPILER"),
                          system_tool("llvm-mt", cache, "CMAKE_MT")])
        if not cache and platform.machine().lower() in ("amd64", "x86_64") and not shutil.which("ml64"):
            configure.append(system_tool("llvm-ml64", cache, "CMAKE_ASM_MASM_COMPILER"))
    if sys.platform == "darwin":
        configure.append("-DLLDB_USE_SYSTEM_DEBUGSERVER=ON")
    print(f"Configuring LLVM in {build_dir}", flush=True)
    subprocess.run(configure, check=True)
    jobs = args.jobs or os.environ.get("CMAKE_BUILD_PARALLEL_LEVEL") or 8
    subprocess.run(["cmake", "--build", build_dir, "--parallel", str(jobs),
                    "--target", "distribution"], check=True)

    bin_dir = install_toolchain(build_dir, windows)
    if windows:
        # vscode-clangd checks the literal configured path before Windows adds .exe.
        # Expose the same extensionless path in the workspace on every platform.
        clangd = bin_dir / "clangd.exe"
        editor_path = bin_dir / "clangd"
        if not editor_path.exists() or not editor_path.samefile(clangd):
            try:
                editor_path.unlink(missing_ok=True)
                editor_path.hardlink_to(clangd)
            except PermissionError:
                print(f"{editor_path} is in use, so it still names the previous clangd. "
                      "Stop the editor's language server and rerun this script.", flush=True)

    compiler = bin_dir / ("clang++.exe" if windows else "clang++")
    version = subprocess.check_output([compiler, "--version"], text=True)
    if revision not in version:
        raise SystemExit(f"Built compiler does not report the requested revision {revision}")
    probe = "#include <clang_reflection.hpp>\nstruct probe { int value; };\nenum class probe_enum { value };\n" \
            "static_assert(reflection<probe>::variable_count == 1);\nstatic_assert(enum_reflection<probe_enum>::enumerator_count == 1);\n"
    subprocess.run([compiler, "-std=c++23", "-fsyntax-only", "-x", "c++", "-"], input=probe, text=True, check=True)
    wasm_probe = build_dir / "probe.wasm"
    subprocess.run([compiler, "--target=wasm32", "-nostdlib", "-O2", "-Wl,--no-entry", "-Wl,--export=probe",
                    "-o", wasm_probe, "-x", "c++", "-"], input='extern "C" int probe(int value) { return value + 1; }\n',
                   text=True, check=True)
    if wasm_probe.read_bytes()[:4] != b"\0asm":
        raise SystemExit("The WebAssembly probe did not produce a module")
    wasm_probe.unlink()


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as error:
        sys.exit(error.returncode)
