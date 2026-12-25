# Dependency analysis

From a configured [reflection build](build_system.md), run the following with Python, CMake and `llvm-nm` on PATH.

```powershell
python scripts/dependency_report.py
```

The script builds client and server and writes separate inputs and reports in `build/reflection-game/dependencies/{client,server}`. Each compilation database contains the original commands for first-party translation units in that executable, including the client's audio library. Shared source files retain the appropriate profile flags. Imported headers can still include SDK and third-party code.

In `components.csv`, an edge runs from the component using a symbol to the component emitting its definition. The weight counts distinct consumer-file and symbol pairs. Open `references.csv` for the source files and linker names. Components follow the first directory under `src`, with one more level for `target-client`. The terminal lists groups where every component can reach every other through one or more edges.

These reports use externally visible references with exactly one defining first-party object. Inline calls eliminated during compilation, header-only type uses, indirect dispatch and ambiguous providers can all escape this measurement. A template's emitting file can also differ from its declaration site.

## Trying a source analyzer

For CppDepend, create a project, select **Import CMake / Clang JSON Compilation Database**, and choose the generated client or server `compile_commands.json`. Scope the dependency matrix to first-party code under `src` and triangularize it to group cycles. Save one project per profile. [CppDepend import guide](https://www.cppdepend.com/documentation/analyzing-game-engines.html)

For SciTools Understand, install and activate the product, then run these commands from the repository root with `und` on PATH. Repeat with `server` in the path for the other profile. Run the create and add commands once per database.

```powershell
$analysisDir = "build/reflection-game/dependencies/client"
und -db "$analysisDir/retrodrive.und" create -languages C++
und -db "$analysisDir/retrodrive.und" add -cmake "$analysisDir/compile_commands.json"
und -db "$analysisDir/retrodrive.und" settings -C++AddFoundFilesToProject on
und -db "$analysisDir/retrodrive.und" analyze
```

After a source change, rerun the Python script and then `und ... analyze`. Open the database and inspect Dependency Cycles for the project directories. [Understand CMake import](https://scitools.dev/help/accuracy/build-from-cmake.html)

Before relying on either analyzer, inspect its parse diagnostics for the precompiled header and `clang_reflection.hpp`. Verify that a reference from `network/session.cpp` resolves to `game_state::apply_server_vessels`, then inspect a serialization instantiation that uses the fork's reflection support.
