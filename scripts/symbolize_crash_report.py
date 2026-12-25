"""Name the frames of a RetroDrive crash report with the symbols archive of the same build."""
import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

# A frame is a return address; the fault line names the faulting instruction itself.
LOCATION = re.compile(r"^(  |fault )(\S+) (0x[0-9a-f]+)$")
TOOLCHAIN = Path(__file__).resolve().parents[1] / "llvm-reflection/build/toolchain/bin"


def symbolize(symbolizer, directory, object_name, addresses):
    """Function and source lines per address, inlined frames first, for one module of the build."""
    request = "\n".join(hex(address) for address in addresses) + "\n"
    result = subprocess.run([symbolizer, f"--obj={object_name}"], input=request, text=True,
                            capture_output=True, check=True, cwd=directory)
    blocks = [block.splitlines() for block in result.stdout.strip("\n").split("\n\n")]
    return [[f"{lines[i]} at {lines[i + 1]}" for i in range(0, len(lines) - 1, 2)] for lines in blocks]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("report", type=Path, help="the crash report; - reads it from standard input")
    parser.add_argument("--symbols", type=Path, required=True, help="the release's -symbols.zip, or that archive unpacked")
    args = parser.parse_args()
    symbolizer = shutil.which("llvm-symbolizer", path=TOOLCHAIN) or shutil.which("llvm-symbolizer")
    if not symbolizer:
        parser.error("llvm-symbolizer is missing; run scripts/build_reflection_toolchain.py")
    report = sys.stdin.read() if str(args.report) == "-" else args.report.read_text(encoding="utf-8", errors="replace")
    with tempfile.TemporaryDirectory() as unpacked:
        directory = args.symbols
        if args.symbols.is_file():
            with zipfile.ZipFile(args.symbols) as archive:
                archive.extractall(unpacked)
            directory = Path(unpacked)
        build = json.loads((directory / "manifest.json").read_text(encoding="utf-8"))["game_version"]
        reported = re.search(r"^build (\S+)$", report, re.MULTILINE)
        if not reported or reported[1] != build:
            parser.error(f"the report names build {reported[1] if reported else 'none'}; the symbols are for {build}")
        lines = report.splitlines()
        frames = {}
        for index, line in enumerate(lines):
            match = LOCATION.match(line)
            if not match:
                continue
            # One byte back from a return address lands inside the call that made it.
            address = int(match[3], 16) - (1 if match[1] == "  " else 0)
            # A Windows module carries its own debug link to the PDB beside it; Linux keeps .debug files.
            for candidate in (match[2], match[2] + ".debug"):
                if (directory / candidate).is_file():
                    frames.setdefault(candidate, []).append((index, address))
                    break
        names = {}
        for object_name, entries in frames.items():
            named = symbolize(symbolizer, directory, object_name, [address for _, address in entries])
            names.update({index: frame for (index, _), frame in zip(entries, named)})
    for index, line in enumerate(lines):
        print(line)
        for frame in names.get(index, []):
            print(f"      {frame}")


if __name__ == "__main__":
    main()
