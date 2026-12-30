# Build discovery and identity

`scripts/project.py` owns source discovery, path tags, executable profiles, include roots, and the build ID. It uses Python 3.10+ and the standard library. There are no per-file source catalogs. CMake supplies its target platform/configurations, watches the input trees for additions and removals, and consumes the generated lists. A separate build step generates the identity header. CMake handles compilation and dependency linking.

## Reflection compiler for serialization

The game builds only with this reflection compiler. CMake checks for `<clang_reflection.hpp>` at configure time and stops with an error under any other compiler; there is no fallback.

RetroDrive records the compiler revision as a Git submodule at `./llvm-reflection`. From an existing RetroDrive checkout, run these commands to download that revision and verify it. The fork resolves relative to the RetroDrive remote and uses the same Git transport.

```sh
git submodule update --init -- llvm-reflection
git submodule status -- llvm-reflection
git -C llvm-reflection log -1 --oneline
```

Git normally leaves the submodule at a detached HEAD so everyone builds the same revision. A space before the commit hash in the status output means the checkout matches RetroDrive's pin. A leading `-` means it still needs initialization. A leading `+` means it is at a different commit. Run the update command again after pulling a change to RetroDrive's pin. Once the pin is committed and pushed on a RetroDrive branch, a new clone can fetch both repositories at once. Replace `<branch>` with that branch's name.

```sh
git clone --branch <branch> --recurse-submodules git@github.com:sdauwidhwa/retrodrive3.git
```

From the repository root, run the VS Code task **bootstrap reflection toolchain** once, or run the equivalent command with Python 3.10 or newer. Use `python3` on systems where that is the Python 3 executable.

```sh
python scripts/build_reflection_toolchain.py
```

The script uses the system LLVM tools on `PATH`, CMake, and Ninja. On Windows it uses `clang-cl` with the MSVC C++ Build Tools and Windows SDK. Its Ninja files, object files and intermediate tools go in `llvm-reflection/build`. LLVM builds its host tools in the bin directory and its resource headers in the lib directory under that tree. It builds the host and WebAssembly targets and lld for `wasm-ld`, then copies the tools the game build and the editor use, with clang's headers and `llvm-symbolizer` for crash reports, to `llvm-reflection/build/toolchain` as plain files, though on Linux `clang`, `clang++` and `wasm-ld` are symlinks in the Ninja tree; unchanged files are skipped. Nothing uses the Ninja tree's `bin` directly: it also holds lld's other linkers, and clang prefers linkers beside itself, but that `lld-link` lacks libxml2 to merge the game's manifest, so the game must keep finding the system's. The bootstrap then checks that the resulting compiler provides `<clang_reflection.hpp>` and compiles a WebAssembly module. With `--source`, the build directory defaults to `build` inside that LLVM checkout. Use `--build-dir` to select an existing build configured for the same source and absolute path. For a Windows cache configured with MSVC's `ml64`, run this from the x64 Native Tools prompt. Rerun the bootstrap after changing the fork. When replacing an installed compiler, use `cmake --build --preset game --clean-first` for the next game build to refresh its objects and precompiled headers.

In VS Code, **Run Build Task** (`Ctrl+Shift+B`) uses `.vscode/tasks.json` to pass the reflection compiler paths to CMake. The `game` preset selects Ninja and the build directory. For a terminal build, pass the compiler paths at configure time. Use `--fresh` once if the build directory was previously configured with `cmake/reflection-toolchain.cmake` or a different compiler.

```sh
cmake --preset game -DCMAKE_C_COMPILER="$PWD/llvm-reflection/build/toolchain/bin/clang" -DCMAKE_CXX_COMPILER="$PWD/llvm-reflection/build/toolchain/bin/clang++"
cmake --build --preset game
```

On Windows, use PowerShell with the `.exe` paths.

```powershell
cmake --preset game "-DCMAKE_C_COMPILER=$PWD/llvm-reflection/build/toolchain/bin/clang.exe" "-DCMAKE_CXX_COMPILER=$PWD/llvm-reflection/build/toolchain/bin/clang++.exe"
cmake --build --preset game
```

The preset writes its compilation database to `build/game`. Client, server, and debug symbols use the existing `build/game/artifacts/RelWithDebInfo` directory. Install the workspace's recommended **clangd** and **LLDB DAP** extensions. Accept the workspace clangd path if prompted. After bootstrapping, run **clangd: Restart language server** if the editor was already open. The workspace points clangd to the fork and the preset's compilation database. **F5** on `launch-client` and the multiplayer compound use the fork's `lldb-dap` debugger. [clangd extension](https://github.com/clangd/vscode-clangd) · [LLVM debugger extension](https://lldb.llvm.org/use/lldbdap.html)

### Serialization

`src/utils/serial/` serializes any aggregate through reflection, member by member in declaration order. It also handles numbers, enums, strings, glm vectors and quaternions, `std::array`, C arrays, `std::vector`, `std::optional`, `std::shared_ptr` and `std::variant`.

| Format | API | Use |
| --- | --- | --- |
| Untagged binary | `serial::to_binary` / `from_binary` | Saves and network messages, where the build ID guarantees identical types on both sides. |
| Tagged binary | `serial::to_tagged_binary` / `from_tagged_binary` | Data that must survive type changes: members are keyed by name hash, unknown ones are skipped, missing ones keep defaults. |
| JSON | `serial::to_json` / `from_json` | Readable output and input, with the same rules as tagged binary. |

A type customizes serialization with functions declared next to it and found by argument-dependent lookup: `serial_valid(const T&) -> bool` rejects a value on write and after read, and `constexpr serial_skip(const T*)` returns the names of members to leave out, such as runtime pointers.

The reflection compiler lists the enumerators of an enum, so any enum can be serialized without a table. Binary stores the underlying integer. JSON writes the enumerator's name and reads either the name or the integer. When enumerators share a value, JSON writes the first one. A value that no enumerator declares, including a combination of bits, is rejected on write and read. An enumerator named `count` is a bound, not a value, and is rejected too.

## Local build directories

| Directory | Contents |
| --- | --- |
| `llvm-reflection/build/` | LLVM's disposable Ninja tree. CMake records absolute paths here. Configure a fresh tree when changing its location. |
| `llvm-reflection/build/toolchain/` | Reflection compiler, `wasm-ld`, debugger, and language server used by the game and editor, copied from the Ninja tree. |
| `build/game/` | Game preset build, configuration-specific executables, and release ZIPs. |

Normal CMake configure runs `scripts/project.py`, which writes `project.json` (classified sources by executable and configuration) and `sources.cmake` (the corresponding CMake source and include lists) to `<binary directory>/generated/`.

Use `cmake --build --preset game --target clean` to clean the game binaries.

## Project scripts

Run these from the repository root with Python 3.10 or newer. On Linux, use `python3` where `python` is unavailable.

| Command | What it does |
| --- | --- |
| `python scripts/format.py` | Formats repository C and C++ files with `clang-format`. |
| `python scripts/symbolize_crash_report.py <report> --symbols <release>-symbols.zip` | Names the frames of a crash report with the symbols archive of its build, using the toolchain's `llvm-symbolizer` ([Crash reports](#crash-reports)). |
| `python scripts/purge.py --dry-run` | Lists local saves, logs, caches and build outputs that `purge.py` would delete, including release ZIPs. |
| `python scripts/setup_arch.py` | Updates the Arch Linux system and installs development dependencies with `paru`. |
| `python scripts/build_reflection_toolchain.py` | Builds the reflection compiler and editor tools. |
| `python scripts/generate_vscode_launch_config.py` | Regenerates `.vscode/launch.json` from the shared launch settings. Edit the script when changing the launch profiles. |

CMake runs `scripts/project.py` for source discovery and build identity and `scripts/package_release.py` for release packaging.

## Dependencies

`cmake/dependencies.cmake` declares the pinned third-party libraries and locates the system SDKs and build tools. CMake FetchContent keeps the downloaded sources and compiled dependencies in `_deps/` inside each build directory. The reflection compiler is a separate Git submodule with its own build directory. `src/third-party/musl` holds musl's math functions, built as the `musl_math` library ([simulation.md](simulation.md#deterministic-math)).

## Windows manifest

Both executables embed `src/target-runtime/windows/retrodrive.manifest`, which sets the process code page to UTF-8 (Windows 10 1903 and later). Narrow Windows calls, `argv`, `fopen` in third-party libraries and `std::filesystem::path::string()` then use UTF-8, so working directories, save paths and arguments outside the system code page work. `cmake/targets.cmake` lists it as a source, and the linker merges it into the embedded manifest.

## Internal release package

Run `cmake --build --preset game --target retrodrive_package`. The ZIP in `build/game/releases/RelWithDebInfo/` contains the client, server, shader sources, font atlas, deposit models, data patches and DXC runtime, the reflection compiler's `clang` and `wasm-ld` with clang's headers in `compiler/`, the WebAssembly SDK in `sdk/`, and the license of every shipped library in `licenses/` ([game_data.md](game_data.md#authoring)). Windows packages also stage the installed Visual C++ runtime DLLs, beside the executables and again in `compiler/bin`. Unpack into a writable directory and run the client or server. Beside the ZIP, `<release>-symbols.zip` holds the debug information the package leaves out ([Crash reports](#crash-reports)).

`RETRODRIVE_LICENSES` in `cmake/dependencies.cmake` names each shipped library's license files in the sources CMake fetched; DXC's, which the Vulkan SDK lacks, is downloaded from the DXC commit the SDK's `dxcompiler` reports, checked by SHA-256. Packaging fails when a listed file is missing. A new dependency needs its entry there. Not yet covered: the notices of the Rust crates inside Wasmtime's prebuilt library, which Wasmtime does not publish (collecting them needs cargo and network once per Wasmtime update), and `assets/Unifont_Full_Map.png`, a chart of GNU Unifont 16.0's Plane 0, which has no license entry.

The `runtime_resources` target, a dependency of both client and server, copies only shared libraries (DXC and, on Windows, the Visual C++ runtime) into the configuration's artifact directory. The build copies no game content, so nothing edited at run time lands in a build directory. Development runs point `RETRODRIVE_PATH_DATA`, `RETRODRIVE_PATH_ASSETS` and `RETRODRIVE_PATH_SHADERS` at the checkout's `data`, `assets` and `src/target-client/graphics/shaders`; the generated VS Code launches do this. The release packager assembles the content from the checkout: `src/target-client/graphics/shaders/*.hlsl` to `shaders/`, `assets/Unifont_Full_Map.png` to `assets/`, `assets/deposits/*.gltf` to `assets/deposits/` and `data/<patch>/*.json` to `data/<patch>/`. The other textures and models in the source `assets/` directory stay in the checkout. To ship another asset, add it to `CONTENT` in `scripts/package_release.py`. A packaged executable finds these directories next to itself. The client requires a compatible Vulkan driver. Set `RETRODRIVE_RELEASE_NAME` at configure time to use a candidate name such as `retrodrive-internal-0.1-rc1`. The default includes the game ID. The manifest records the Git commit and working-tree status, game ID, toolchain provenance, OS, architecture, configuration and payload SHA-256 hashes. For a reflection build, packaging checks the installed reflection header against the pinned source. An older driver revision is accepted only when the intervening changes are confined to that header, Clang documentation and tests. The package command prints the ZIP hash and preserves any earlier candidate with the same name. Build each platform's archive in its own destination.

## Crash reports

- **When.** An exception reaching `main`, `std::terminate`, invalid memory access and `abort` write a crash report (`target-runtime/crash_report.hpp`). Windows uses an unhandled-exception filter and a `SIGABRT` handler; Linux uses signal handlers for `SIGSEGV`, `SIGBUS`, `SIGILL`, `SIGFPE` and `SIGABRT`, on an alternate stack for the main thread.
- **What.** The reason, the build ID, for invalid memory access the faulting instruction's module and address (`fault`), then each frame's module and its return address within that module, to stderr and to `<logs>/<run>_crash.txt`. cpptrace collects the frames; inside a Linux signal handler, glibc's `backtrace`, warmed up at start, collects them and cpptrace's signal-safe lookup finds their modules.
- **Symbols stay secret.** Packages carry no debug information. Packaging also writes `<release>-symbols.zip`: on Windows the executables and their PDBs; on Linux the debug information split out with `objcopy`, while the packaged executables are stripped and linked to it. Keep every symbols archive: it is the only way to name that build's frames. `scripts/symbolize_crash_report.py` does so with the toolchain's `llvm-symbolizer`.
- **No developer paths.** Executables carry checkout-relative source paths (`-fmacro-prefix-map`) and only their PDB's file name (`/pdbaltpath`); the symbols keep full paths.
- **On a developer's machine** the build still has its symbols, so an exception reaching `main` is also printed with names: through DbgHelp and the PDBs on Windows, and on Linux through the system's `addr2line`, run from `PATH` when installed. Without source lines, as from a package, nothing is named: names from exported symbols alone mislead.
- **Test.** CTest's `crash_report` test runs itself once per failure (invalid memory access, `abort`, `std::terminate`, an exception) and checks each child's report.
- **Limits.** A crash inside the dynamic loader can deadlock the Linux handler. A stack overflow is reported only on the main thread: Linux worker threads have no alternate stack, and Windows guarantees the handler 64 KB of stack only on the main thread.

## Path tags

The generator scans `src/` recursively for `.cpp`, `.cc`, and `.cxx` translation units. An untagged file is included in every profile. Tags are whole directory segments, matched without case sensitivity; a filename such as `windows.cpp` is not a tag.

| Group | Recognized segments | Matching rule |
| --- | --- | --- |
| Target | `target-client`, `target-headless`, `target-runtime` | Every target tag present must be a capability of the executable profile. |
| Platform | `windows`, `linux`, `macos` | Match the CMake **target** system, independent of the machine running Python. |
| Build type | `debug`, `release`, `relwithdebinfo`, `minsizerel` | Match the exact CMake configuration; `debug` does not include `RelWithDebInfo`. |

Each group is independent: an absent group imposes no restriction. Every tag present is required. Nested tags accumulate, regardless of their order. Conflicting platform/build-type tags and unknown `target-*` tags are errors rather than silently ignored source files.

| Example | Included in |
| --- | --- |
| `src/gameplay/new_system.cpp` | Both game executables, on every platform/configuration. |
| `src/target-client/gameplay/view.cpp` | Client, on every platform/configuration. |
| `src/windows/system.cpp` | All profiles on Windows, in every configuration. |
| `src/debug/diagnostics.cpp` | All profiles in Debug, on every platform. |
| `src/target-client/windows/debug/view.cpp` | Client on Windows in Debug. |

Profiles are declared in Python:

| Executable | Target capabilities |
| --- | --- |
| `client` | `runtime`, `headless`, `client` |
| `server` | `runtime`, `headless` |

`headless` is a capability: the combined client also supports headless launch modes. Common gameplay code normally needs no target tag. `target-runtime` selects production entry points. The headless source set stays a subset of the combined client's source set.

Source roots and matching tag directories become compiler include roots. For example, files under `src/target-client/graphics/` keep using `#include "graphics/..."`. Tag directories with build-type restrictions receive configuration-specific include paths. Multi-config generators receive configuration-specific source expressions, so Debug-only sources do not leak into Release builds.

Adding, deleting, or moving a source is picked up by `cmake --build` through CMake's input-tree watcher. No manual list update or separate configure command is required. Unknown custom build configurations can compile untagged files; the four standard build-type tags above remain exact.

## Line endings

`.gitattributes` stores text files with LF and checks them out with LF on every platform, overriding Git for Windows' default `core.autocrlf=true`; `.bat` and `.cmd` files get CRLF. `llvm-reflection` is its own repository and does not read it, so a Windows checkout of the fork follows `core.autocrlf`. To convert an existing checkout with no uncommitted changes, run `git rm -r -q --cached . && git reset -q --hard`; ignored and untracked files are left alone. `.vscode/settings.json` makes VS Code create new files with LF.

## Build ID

The ID is a SHA-256 manifest hash: normalize CRLF to LF, hash each included file's contents, append its repository-relative path and digest to a sorted manifest prefixed with `retrodrive-world-v1\nchunk_cells=32\n`, then hash that manifest.

Identity inputs are production C++ and C source/header/`.inc`/HLSL files under `src/`, the source discovery and release packaging scripts, CMake scripts/templates, and `CMakeLists.txt`. All platform and build-type variants are hashed, including those not compiled by the current target. Files the server profile never builds, those under a `target-client` folder (the client's UI, rendering and input), are excluded: they cannot change saves or what the server sends, so editing them keeps saves loadable and lets such clients join. A client whose own decoding of messages went wrong would then fail after joining rather than be refused. Documentation, assets, and build outputs are excluded.

Editing a file's contents changes the ID even when its path stays the same. Source content edits do not rerun CMake configuration. The `retrodrive_build_identity` target runs Python before compilation, including explicit executable target builds, and writes `build_identity.hpp` only when its contents change. Normal compiler dependencies rebuild the edited source and consumers of the changed header; unrelated object files remain untouched. The identity header is not part of the precompiled header. Source additions/removals and changes to Python discovery rules or CMake scripts still trigger configuration. Assets may be absent or downloaded at runtime; their presence and contents do not affect the build ID.

The ID therefore stays independent of selected executable, target OS, build configuration, source directory location, and CRLF/LF checkout differences. It does not hash compiler binaries, SDKs, downloaded dependency contents, or command-line compiler flags. Matching IDs remain a project content compatibility policy, not proof of identical binaries or floating-point results.

`<binary directory>/generated/` contains:

- `sources.cmake`: source/include lists and profile capabilities generated during configuration.
- `project.json`: a reviewable source inventory per profile/configuration, generated during configuration.
- `build_identity.hpp`: the shared ID and fixed chunk size generated during the build and embedded in all executables.
- `identity.json`: the build ID and its input inventory, generated during the build.

Unchanged generated files retain their timestamps to avoid unnecessary recompilation. Saved games require the exact platform-independent build ID and the same game data ([game_data.md](game_data.md#multiplayer-and-saves)).
