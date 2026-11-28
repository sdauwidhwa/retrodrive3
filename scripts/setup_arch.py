"""Install RetroDrive development packages on Arch Linux using paru."""

import argparse
import shutil
import subprocess
import sys


PACKAGES = (
    "base-devel", "cmake", "ninja", "python", "clang", "clang-tools-extra", "lld", "git",
    "pkgconf", "glfw", "vulkan-headers", "spirv-tools", "directx-shader-compiler",
    "vulkan-memory-allocator", "liburing", "alsa-lib",
)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.parse_args()
    paru = shutil.which("paru")
    if sys.platform != "linux" or not paru:
        parser.error("requires Arch Linux with paru on PATH")
    subprocess.run([paru, "-Syu", "--needed"], check=True)
    subprocess.run([paru, "-S", "--needed", *PACKAGES], check=True)


if __name__ == "__main__":
    main()
