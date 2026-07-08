#!/usr/bin/env bash

set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$repo_root"

if ! command -v clang-format >/dev/null 2>&1; then
    echo "error: clang-format is not installed or not in PATH" >&2
    exit 1
fi

if [[ ! -f .clang-format ]]; then
    echo "error: .clang-format not found in $repo_root" >&2
    exit 1
fi

mapfile -d '' files < <(
    find . \
        \( -name .git -o -name build \) -prune -o \
        -type f \
        \( \
            -name '*.c' -o -name '*.cc' -o -name '*.cpp' -o -name '*.cxx' -o \
            -name '*.h' -o -name '*.hh' -o -name '*.hpp' -o -name '*.hxx' \
        \) \
        -print0
)

if [[ ${#files[@]} -eq 0 ]]; then
    echo "No C/C++ files found."
    exit 0
fi

echo "Formatting ${#files[@]} files..."
clang-format -i --style=file "${files[@]}"
echo "Done."
