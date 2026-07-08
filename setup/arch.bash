#!/usr/bin/env bash
set -euo pipefail


BASE_PACKAGES=(
  base-devel
  cmake
  ninja
  clang
  clang-tools-extra
  lld
  git
  pkgconf
  glfw
  vulkan-headers
  spirv-tools
  directx-shader-compiler
  vulkan-memory-allocator
  liburing
)

echo "==> Syncing package database and upgrading system"
paru -Syu --needed

echo "==> Installing development packages"
paru -S --needed "${BASE_PACKAGES[@]}"

echo
cat <<'POST'
Setup complete.

Notes:
- DXC package installs headers and both runtime libs used by this project:
  - /usr/include/dxc/dxcapi.h
  - /usr/lib/libdxcompiler.so
  - /usr/lib/libdxil.so
- MinGW-w64 cross compilers (for Windows builds) are installed under:
  - /usr/bin/x86_64-w64-mingw32-gcc
  - /usr/bin/x86_64-w64-mingw32-g++
  - /usr/x86_64-w64-mingw32
- Windows cross-builds also need Windows-target dependency packages in the toolchain/sysroot prefix
  (default: `/usr/x86_64-w64-mingw32`), including Vulkan, GLFW, and DXC/DXIL import libraries.
  This script installs the Linux/host packages above, but not those target-side libraries.
- If `./build.bash --windows-only` fails with `Could NOT find Vulkan` (or GLFW/DXC), install the
  Windows-target packages in your chosen prefix (common approach: MSYS2 `mingw64` packages) and
  point the toolchain there, e.g. `--windows-arg -DMINGW_PREFIX=/path/to/mingw64`.
- Expected Windows-target files include:
  - `include/vulkan/vulkan.h`
  - `lib/libvulkan-1.dll.a`
  - `lib/cmake/glfw3/*` or equivalent GLFW import/static libs
  - `lib/libdxcompiler.dll.a` and `lib/libdxil.dll.a`
- Vulkan runtime/driver packages are intentionally not installed by this script.
POST
