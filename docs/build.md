# Build discovery and identity

`tools/build/project.py` owns source discovery, path tags, executable profiles, include roots, and
the build ID. It uses Python 3.10+ and the standard library. There are no per-file source catalogs.
CMake supplies its target platform/configurations, watches the input trees for additions and removals,
and consumes the generated lists. A separate build step generates the identity header. Compilation, dependency linking, and test registration
remain ordinary CMake wiring.

## Path tags

The generator scans `src/` and `tests/` recursively for `.cpp`, `.cc`, and `.cxx` translation units.
An untagged file is included in every profile. Tags are whole directory segments, matched without
case sensitivity; a filename such as `windows.cpp` is not a tag.

| Group | Recognized segments | Matching rule |
| --- | --- | --- |
| Target | `target-client`, `target-headless`, `target-test`, `target-runtime` | Every target tag present must be a capability of the executable profile. |
| Platform | `windows`, `linux`, `macos` | Match the CMake **target** system, independent of the machine running Python. |
| Build type | `debug`, `release`, `relwithdebinfo`, `minsizerel` | Match the exact CMake configuration; `debug` does not include `RelWithDebInfo`. |

Each group is independent: an absent group imposes no restriction. Every tag present is required.
Nested tags accumulate, regardless of their order. Conflicting platform/build-type tags and unknown
`target-*` tags are errors rather than silently ignored source files.

| Example | Included in |
| --- | --- |
| `src/gameplay/new_system.cpp` | All four executables, on every platform/configuration. |
| `src/target-client/gameplay/view.cpp` | Client and client tests, on every platform/configuration. |
| `src/target-client/target-test/perf/check.cpp` | Client tests only. |
| `src/windows/system.cpp` | All profiles on Windows, in every configuration. |
| `src/debug/diagnostics.cpp` | All profiles in Debug, on every platform. |
| `src/target-client/windows/debug/view.cpp` | Client/client tests on Windows in Debug. |

Profiles are declared in Python:

| Executable | Target capabilities |
| --- | --- |
| `client` | `runtime`, `headless`, `client` |
| `server` | `runtime`, `headless` |
| `retrodrive_tests` | `headless`, `test` |
| `retrodrive_client_tests` | `headless`, `client`, `test` |

`headless` is a capability: the combined client also supports headless launch modes. Common
gameplay code normally needs no target tag. `target-runtime` selects production entry points;
`target-test` selects the test driver and test-only code. The headless production source set stays
a subset of the combined client's source set.

Source roots and matching tag directories become compiler include roots. For example, files under
`src/target-client/graphics/` keep using `#include "graphics/..."`. Tag directories with build-type
restrictions receive configuration-specific include paths. Multi-config generators receive
configuration-specific source expressions, so Debug-only sources do not leak into Release builds.

Adding, deleting, or moving a source is picked up by `cmake --build` through CMake's input-tree
watcher. No manual list update or separate configure command is required. Unknown custom build
configurations can compile untagged files; the four standard build-type tags above remain exact.

## Build ID

Python preserves the SHA-256 manifest scheme: normalize CRLF to LF, hash each included file's contents, append
its repository-relative path and digest to a sorted manifest prefixed with
`retrodrive-world-v1\nchunk_cells=32\n`, then hash that manifest.

Identity inputs are production source/header/`.inc`/HLSL files under `src/` and `tests/`, Python
build scripts under `tools/build/`, CMake scripts/templates, and `CMakeLists.txt`. Files requiring
`target-test` are excluded regardless of location. All platform and build-type variants are hashed,
including those not compiled by the current target. Documentation, assets, build outputs, and
Python test scripts are excluded.

Editing a file's contents changes the ID even when its path stays the same. Source content edits
do not rerun CMake configuration. The `retrodrive_build_identity` target runs Python before
compilation, including explicit executable target builds, and writes `build_identity.hpp` only
when its contents change. Normal compiler dependencies rebuild the edited source and consumers
of the changed header; unrelated object files remain untouched. The identity header is not part
of the precompiled header. Source additions/removals and changes to Python discovery rules or
CMake scripts still trigger configuration. Assets may be absent or downloaded at runtime; their
presence and contents do not affect the build ID.

The ID therefore stays independent of selected executable, target OS, build configuration, source
directory location, and CRLF/LF checkout differences. It does not hash compiler binaries, SDKs,
downloaded dependency contents, or command-line compiler flags. Matching IDs remain a project
content compatibility policy, not proof of identical binaries or floating-point results.

`build/cmake/generated/` contains:

- `sources.cmake`: source/include lists and profile capabilities generated during configuration.
- `project.json`: a reviewable source inventory per profile/configuration, generated during configuration.
- `build_identity.hpp`: the shared ID and fixed chunk size generated during the build and embedded in all executables.
- `identity.json`: the build ID and its input inventory, generated during the build.

Unchanged generated files retain their timestamps to avoid unnecessary recompilation. Saved
terrain continues to use its independent checkpoint/world versions.

`path_source_selection` in CTest runs the Python unit checks and a small native Ninja Multi-Config
fixture. It exercises all three groups, combined client/test restrictions, source addition/deletion,
content-only identity updates without reconfiguration or unrelated recompilation, unchanged-build
timestamps, missing identity-header recovery, Debug/Release isolation, and platform filtering.
