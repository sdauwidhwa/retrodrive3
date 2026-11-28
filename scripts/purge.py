"""Remove local saves, logs, caches and build outputs, except build/_deps."""

import argparse
from pathlib import Path
import shutil
import stat


ROOT = Path(__file__).resolve().parents[1]


def is_link(path: Path) -> bool:
    info = path.lstat()
    return path.is_symlink() or bool(getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dry-run", action="store_true", help="list paths without deleting them")
    args = parser.parse_args()
    build = ROOT / "build"
    targets = [ROOT / name for name in (".cache", "saved_game", "logs")]
    if build.exists() or build.is_symlink():
        if is_link(build) or not build.is_dir():
            parser.error(f"expected a regular directory at {build}")
        targets.extend(sorted(path for path in build.iterdir() if path.name != "_deps"))

    targets = [path for path in targets if path.exists() or path.is_symlink()]
    for path in targets:
        if is_link(path) or path.resolve().parent not in {ROOT, build}:
            parser.error(f"refusing to purge linked path {path}")
    for path in targets:
        print(path.relative_to(ROOT), flush=True)
        if not args.dry_run:
            if path.is_dir():
                shutil.rmtree(path)
            else:
                path.unlink()


if __name__ == "__main__":
    main()
