"""Regression checks for path tags, content identity, and actual CMake discovery/rebuilds."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True
REPOSITORY = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPOSITORY / "tools/build"))
import project

ARGUMENTS = argparse.Namespace(cmake=None, compiler=None, make_program=None)


class SelectionTests(unittest.TestCase):
    def test_groups_are_independent(self):
        for profile, capabilities in project.PROFILES.items():
            for system in ("windows", "linux", "macos"):
                for config in ("Debug", "Release", "RelWithDebInfo", "MinSizeRel"):
                    with self.subTest(profile=profile, system=system, config=config):
                        self.assertTrue(project.matches(project.path_tags("src/shared.cpp"), capabilities, system, config))
                        self.assertEqual(project.matches(project.path_tags("src/windows/only.cpp"), capabilities, system, config), system == "windows")
                        self.assertEqual(project.matches(project.path_tags("src/debug/only.cpp"), capabilities, system, config), config == "Debug")
                        self.assertEqual(project.matches(project.path_tags("src/target-test/only.cpp"), capabilities, system, config), "test" in capabilities)

    def test_all_present_tags_are_required(self):
        tags = project.path_tags("src/target-client/target-test/windows/debug/check.cpp")
        for profile, capabilities in project.PROFILES.items():
            self.assertEqual(project.matches(tags, capabilities, "windows", "Debug"), profile == "retrodrive_client_tests")
            self.assertFalse(project.matches(tags, capabilities, "linux", "Debug"))
            self.assertFalse(project.matches(tags, capabilities, "windows", "Release"))

    def test_whole_directory_segments_and_diagnostics(self):
        self.assertEqual(project.path_tags(r"src\WINDOWS\Debug\foo.cpp"), project.path_tags("src/windows/debug/foo.cpp"))
        self.assertEqual(project.path_tags("src/my-windows-tools/debugger/windows.cpp"), project.Tags())
        for path in ("src/target-typo/foo.cpp", "src/windows/linux/foo.cpp", "src/debug/release/foo.cpp", "src/target-runtime/target-test/foo.cpp"):
            with self.assertRaises(ValueError, msg=path):
                project.path_tags(path)


class FixtureTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="retrodrive build ")
        self.root = Path(self.temporary.name)
        self.add("CMakeLists.txt", "project(fixture)\n")
        self.add("src/shared.cpp", "int shared;\n")
        self.add("src/target-runtime/main.cpp", "int main() {}\n")
        self.add("src/target-client/client.cpp", "int client;\n")
        self.add("src/windows/platform.cpp", "int windows;\n")
        self.add("src/linux/platform.cpp", "int linux;\n")
        self.add("src/debug/diagnostics.cpp", "int debug;\n")
        self.add("src/target-client/target-test/check.cpp", "int check;\n")
        self.add("tests/target-test/test_main.cpp", "int main() {}\n")

    def tearDown(self):
        self.assertTrue(self.root.resolve().is_relative_to(Path(tempfile.gettempdir()).resolve()))
        self.temporary.cleanup()

    def add(self, path, text):
        path = self.root / path
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(text.encode("utf-8"))
        return path


class GeneratorTests(FixtureTests):
    def test_discovery_and_shared_cross_platform_identity(self):
        windows = project.generate(self.root, self.root / "out/windows", "Windows", ["Debug", "Release"])
        linux = project.generate(self.root, self.root / "out/linux", "Linux", ["RelWithDebInfo"])
        windows_identity = project.generate_identity(self.root, self.root / "out/windows")
        linux_identity = project.generate_identity(self.root, self.root / "out/linux")
        self.assertEqual(windows_identity["build_id"], linux_identity["build_id"])
        client = windows["profiles"]["client"]["sources"]
        self.assertIn("src/windows/platform.cpp", client["Release"])
        self.assertNotIn("src/linux/platform.cpp", client["Debug"])
        self.assertIn("src/debug/diagnostics.cpp", client["Debug"])
        self.assertNotIn("src/debug/diagnostics.cpp", client["Release"])
        for config in client:
            self.assertNotIn("src/target-client/target-test/check.cpp", client[config])
            self.assertNotIn("tests/target-test/test_main.cpp", client[config])
        self.assertIn("src/target-client/target-test/check.cpp", windows["profiles"]["retrodrive_client_tests"]["sources"]["Debug"])
        self.assertNotIn("src/target-client/target-test/check.cpp", windows["profiles"]["retrodrive_tests"]["sources"]["Debug"])
        source = self.add("src/new.cpp", "int automatic;\n")
        report = project.generate(self.root, self.root / "out/windows", "Windows", ["Debug", "Release"])
        for profile in report["profiles"].values():
            self.assertIn("src/new.cpp", profile["sources"]["Release"])
        source.unlink()
        self.assertEqual(project.build_identity(self.root)[0], windows_identity["build_id"])

    def test_normalization_and_identity_inputs(self):
        initial = project.build_identity(self.root)[0]
        self.add("src/shared.cpp", "int shared;\r\n")
        self.assertEqual(project.build_identity(self.root)[0], initial)
        self.add("tests/target-test/test_main.cpp", "// changed test\nint main() {}\n")
        self.add("src/target-client/target-test/check.cpp", "// changed test\n")
        self.add("docs/readme.md", "documentation\n")
        self.assertEqual(project.build_identity(self.root)[0], initial)
        self.add("src/shared.cpp", "int shared; // changed production\n")
        self.assertNotEqual(project.build_identity(self.root)[0], initial)
        before = project.build_identity(self.root)[0]
        self.add("tools/build/helper.py", "# build logic\n")
        self.assertNotEqual(project.build_identity(self.root)[0], before)
        before = project.build_identity(self.root)[0]
        (self.root / "src/shared.cpp").rename(self.root / "src/renamed.cpp")
        self.assertNotEqual(project.build_identity(self.root)[0], before)

    def test_unchanged_generated_files_keep_timestamps(self):
        output = self.root / "out"
        project.generate(self.root, output, "Windows", ["Debug"])
        project.generate_identity(self.root, output)
        before = {path.name: path.stat().st_mtime_ns for path in output.iterdir()}
        project.generate(self.root, output, "Windows", ["Debug"])
        project.generate_identity(self.root, output)
        self.assertEqual(before, {path.name: path.stat().st_mtime_ns for path in output.iterdir()})
        with self.assertRaises(ValueError):
            project.generate(self.root, output, "unknown-os", ["Debug"])

    def test_discovery_does_not_hash_or_generate_identity(self):
        output = self.root / "out"
        with mock.patch.object(project, "build_identity", side_effect=AssertionError("configure must not hash")):
            project.generate(self.root, output, "Windows", ["Debug"])
        self.assertFalse((output / "build_identity.hpp").exists())
        self.assertFalse((output / "identity.json").exists())

    def test_identity_is_independent_of_assets(self):
        initial = project.build_identity(self.root)[0]
        asset = self.add("assets/nested/texture.bin", "\x00\r\n\xff")
        added, inputs = project.build_identity(self.root)
        self.assertEqual(added, initial)
        self.assertNotIn("assets/nested/texture.bin", inputs)
        self.add("assets/nested/texture.bin", "\x00\n\xff")
        edited = project.build_identity(self.root)[0]
        self.assertEqual(edited, initial)
        asset = asset.rename(asset.with_name("renamed.bin"))
        renamed = project.build_identity(self.root)[0]
        self.assertEqual(renamed, initial)
        windows = project.generate(self.root, self.root / "out/windows", "Windows", ["Debug"])
        linux = project.generate(self.root, self.root / "out/linux", "Linux", ["Release"])
        windows_identity = project.generate_identity(self.root, self.root / "out/windows")
        linux_identity = project.generate_identity(self.root, self.root / "out/linux")
        self.assertEqual(windows_identity["build_id"], linux_identity["build_id"])
        asset.unlink()
        self.assertEqual(project.build_identity(self.root)[0], initial)


class CMakeTests(FixtureTests):
    def test_real_discovery_and_configuration_filters(self):
        if not ARGUMENTS.cmake:
            self.skipTest("Pass --cmake/--compiler/--make-program to run native integration")
        ninja = ARGUMENTS.make_program
        if not ninja or not Path(ninja).stem.casefold().startswith("ninja"):
            ninja = shutil.which("ninja")
        if not ninja:
            self.skipTest("Ninja is required for the optional multi-config native fixture")
        # No project dependencies: exercise the real bridge and generated source/include lists.
        for path in (self.root / "src", self.root / "tests"):
            self.assertTrue(path.resolve().is_relative_to(self.root.resolve()))
            shutil.rmtree(path)
        self.add("tools/build/project.py", (REPOSITORY / "tools/build/project.py").read_text(encoding="utf-8"))
        bridge = (REPOSITORY / "cmake/project.cmake").as_posix()
        self.add("CMakeLists.txt", f'''cmake_minimum_required(VERSION 3.24)
project(path_tag_fixture LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
file(APPEND "${{PROJECT_BINARY_DIR}}/configure_runs.txt" "configure\n")
include("{bridge}")
foreach(target IN ITEMS client server)
  add_executable(${{target}} ${{RETRODRIVE_SOURCES_${{target}}}})
  add_dependencies(${{target}} retrodrive_build_identity)
  target_include_directories(${{target}} PRIVATE ${{RETRODRIVE_INCLUDES_${{target}}}})
  target_compile_definitions(${{target}} PRIVATE RETRODRIVE_CLIENT=${{RETRODRIVE_CLIENT_${{target}}}})
endforeach()
''')
        main_source = '#include "build_identity.hpp"\n#include <cstdio>\nint platform_probe(); int main() { std::puts(build_identity::id.data()); return platform_probe() - 1; }\n'
        self.add("src/target-runtime/main.cpp", main_source)
        self.add("src/target-client/client.cpp", "#if !RETRODRIVE_CLIENT\n#error client code in headless\n#endif\nint client_probe;\n")
        self.add("src/target-client/target-test/check.cpp", "#error test code in production\n")
        self.add("src/windows/platform.cpp", "#ifndef _WIN32\n#error wrong platform\n#endif\nint platform_probe(){return 1;}\n")
        self.add("src/linux/platform.cpp", "#ifndef __linux__\n#error wrong platform\n#endif\nint platform_probe(){return 1;}\n")
        self.add("src/macos/platform.cpp", "#ifndef __APPLE__\n#error wrong platform\n#endif\nint platform_probe(){return 1;}\n")
        self.add("src/debug/debug.cpp", "#ifdef NDEBUG\n#error debug source in release\n#endif\nint debug_probe;\n")
        self.add("src/release/release.cpp", "#ifndef NDEBUG\n#error release source in debug\n#endif\nint release_probe;\n")
        output = self.root / "build"

        def run(*arguments, success=True):
            result = subprocess.run(arguments, capture_output=True, text=True)
            if success:
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            else:
                self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
            return result

        run(ARGUMENTS.cmake, "-S", str(self.root), "-B", str(output), "-G", "Ninja Multi-Config",
            f"-DCMAKE_CXX_COMPILER={ARGUMENTS.compiler}", f"-DCMAKE_MAKE_PROGRAM={ninja}",
            f"-DPython3_EXECUTABLE={sys.executable}")
        self.assertFalse((output / "generated/build_identity.hpp").exists())
        for config in ("Debug", "Release"):
            run(ARGUMENTS.cmake, "--build", str(output), "--config", config, "--target", "client", "server")
        report_path = output / "generated/identity.json"
        header = output / "generated/build_identity.hpp"
        configure_runs = output / "configure_runs.txt"
        configured = configure_runs.read_bytes()
        build_files = {path: path.stat().st_mtime_ns for path in output.rglob("*.ninja")}

        def object_timestamps():
            return {path: path.stat().st_mtime_ns for path in output.rglob("*")
                    if path.suffix in {".obj", ".o"} and "Debug" in path.parts}

        def assert_no_reconfigure():
            self.assertEqual(configure_runs.read_bytes(), configured)
            self.assertEqual(build_files, {path: path.stat().st_mtime_ns for path in build_files})

        def assert_embedded_identity():
            executable = output / "Debug" / ("client.exe" if sys.platform == "win32" else "client")
            self.assertEqual(run(str(executable)).stdout.strip(), json.loads(report_path.read_text(encoding="utf-8"))["build_id"])

        assert_embedded_identity()
        header_time = header.stat().st_mtime_ns
        objects = object_timestamps()
        self.assertTrue(objects)
        run(ARGUMENTS.cmake, "--build", str(output), "--config", "Debug", "--target", "client")
        self.assertEqual(header.stat().st_mtime_ns, header_time)
        self.assertEqual(object_timestamps(), objects)
        assert_no_reconfigure()
        initial = json.loads(report_path.read_text(encoding="utf-8"))["build_id"]
        asset = self.add("assets/nested/texture.bin", "\x00\r\n")
        run(ARGUMENTS.cmake, "--build", str(output), "--config", "Debug", "--target", "client")
        added = json.loads(report_path.read_text(encoding="utf-8"))["build_id"]
        self.assertEqual(added, initial)
        self.add("assets/nested/texture.bin", "\x00\n")
        run(ARGUMENTS.cmake, "--build", str(output), "--config", "Debug", "--target", "client")
        self.assertEqual(json.loads(report_path.read_text(encoding="utf-8"))["build_id"], initial)
        asset.unlink()
        run(ARGUMENTS.cmake, "--build", str(output), "--config", "Debug", "--target", "client")
        self.assertEqual(json.loads(report_path.read_text(encoding="utf-8"))["build_id"], initial)
        before = json.loads(report_path.read_text(encoding="utf-8"))["build_id"]
        self.add("src/target-runtime/main.cpp", main_source + "// changed\n")
        run(ARGUMENTS.cmake, "--build", str(output), "--config", "Debug", "--target", "client")
        self.assertNotEqual(json.loads(report_path.read_text(encoding="utf-8"))["build_id"], before)
        assert_no_reconfigure()
        assert_embedded_identity()
        after = object_timestamps()
        main_objects = [path for path in objects if path.name.startswith("main.cpp.") and "client.dir" in path.parts]
        self.assertTrue(main_objects)
        for path, timestamp in objects.items():
            if path in main_objects:
                self.assertNotEqual(after[path], timestamp)
            else:
                self.assertEqual(after[path], timestamp, f"Unrelated object rebuilt: {path}")
        # Even a source excluded from this platform affects the shared identity at build time.
        before = json.loads(report_path.read_text(encoding="utf-8"))["build_id"]
        self.add("src/macos/platform.cpp", "#ifndef __APPLE__\n#error wrong platform\n#endif\nint platform_probe(){return 1;} // changed\n")
        run(ARGUMENTS.cmake, "--build", str(output), "--config", "Debug", "--target", "client")
        self.assertNotEqual(json.loads(report_path.read_text(encoding="utf-8"))["build_id"], before)
        assert_no_reconfigure()
        assert_embedded_identity()
        # A missing generated header is restored without reconfiguration.
        header.unlink()
        run(ARGUMENTS.cmake, "--build", str(output), "--config", "Debug", "--target", "client")
        self.assertTrue(header.exists())
        assert_no_reconfigure()
        added = self.add("src/automatic.cpp", '#error "new untagged source was automatically discovered"\n')
        failed = run(ARGUMENTS.cmake, "--build", str(output), "--config", "Debug", "--target", "client", success=False)
        self.assertIn("new untagged source was automatically discovered", failed.stdout + failed.stderr)
        added.unlink()
        run(ARGUMENTS.cmake, "--build", str(output), "--config", "Debug", "--target", "client")
        self.add("src/target-test/new_test.cpp", "#error test source must stay out of production\n")
        run(ARGUMENTS.cmake, "--build", str(output), "--config", "Release", "--target", "client", "server")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--cmake")
    parser.add_argument("--compiler")
    parser.add_argument("--make-program")
    ARGUMENTS, remaining = parser.parse_known_args()
    unittest.main(argv=[sys.argv[0], *remaining])
