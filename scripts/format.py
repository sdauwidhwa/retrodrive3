"""Format RetroDrive's C and C++ files with clang-format."""

import argparse
import os
from pathlib import Path
import shutil
import subprocess


ROOT = Path(__file__).resolve().parents[1]
SUFFIXES = {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx"}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dry-run", action="store_true", help="list files without formatting them")
    args = parser.parse_args()
    paths = subprocess.check_output(["git", "ls-files", "-z", "--cached", "--others", "--exclude-standard"], cwd=ROOT)
    files = sorted({name for name in os.fsdecode(paths).split("\0")
                    if Path(name).suffix in SUFFIXES and (ROOT / name).is_file()
                    and not (ROOT / name).is_symlink()})
    if args.dry_run:
        print("\n".join(files))
        return
    formatter = shutil.which("clang-format")
    if not formatter:
        parser.error("clang-format is required on PATH")
    print(f"Formatting {len(files)} files", flush=True)
    for name in files:
        subprocess.run([formatter, "-i", "--style=file", f"./{name}"], cwd=ROOT, check=True)


if __name__ == "__main__":
    main()
