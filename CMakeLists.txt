cmake_minimum_required(VERSION 3.24)
project(retrodrive LANGUAGES C CXX)

# C++ settings
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Serialization requires the reflection compiler built from ./llvm-reflection (docs/build_system.md).
include(CheckCXXSourceCompiles)
check_cxx_source_compiles([[
#include <clang_reflection.hpp>
struct probe { int value; };
enum class probe_enum { value };
static_assert(reflection<probe>::variable_count == 1);
static_assert(enum_reflection<probe_enum>::enumerator_count == 1);
int main() {}
]] RETRODRIVE_REFLECTION_COMPILER)
if(NOT RETRODRIVE_REFLECTION_COMPILER)
  message(FATAL_ERROR "RetroDrive requires the current reflection compiler: run scripts/build_reflection_toolchain.py, "
    "then configure with -DCMAKE_CXX_COMPILER=<repo>/llvm-reflection/build/toolchain/bin/clang++ (see docs/build_system.md).")
endif()

# Each game build tree and configuration owns its binaries and runtime resources.
set(RETRODRIVE_ARTIFACT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/artifacts/$<CONFIG>")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${RETRODRIVE_ARTIFACT_DIRECTORY}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${RETRODRIVE_ARTIFACT_DIRECTORY}")
set(CMAKE_PDB_OUTPUT_DIRECTORY "${RETRODRIVE_ARTIFACT_DIRECTORY}")

# Executables carry checkout-relative source paths (__FILE__, std::source_location) and only the
# PDB's file name, so they name no developer's folders. The secret symbols keep full paths.
add_compile_options("-fmacro-prefix-map=${PROJECT_SOURCE_DIR}/=")
if(WIN32)
  add_link_options("LINKER:/pdbaltpath:%_PDB%")
endif()

include(cmake/dependencies.cmake)
include(cmake/project.cmake)
include(cmake/targets.cmake)

retrodrive_add_executable(server)
retrodrive_add_executable(client)
# The SDK's example server scripts, beside the executables (docs/game_data.md#server-scripts).
foreach(example hello factions)
  retrodrive_add_webassembly_module(sdk_example_${example} "${RETRODRIVE_ARTIFACT_DIRECTORY}/sdk_examples/${example}.wasm" "${PROJECT_SOURCE_DIR}/sdk/examples/${example}.cpp")
  add_dependencies(server sdk_example_${example})
  add_dependencies(client sdk_example_${example})
endforeach()
# Only shared libraries are staged beside the executables, besides what the build compiles there,
# such as the SDK examples above. Development runs read shaders, assets
# and data patches from the checkout through the RETRODRIVE_PATH_* environment variables;
# scripts/package_release.py assembles them.
set(runtime_outputs)
function(stage_runtime_file source directory)
  get_filename_component(name "${source}" NAME)
  if(ARGC GREATER 2)
    set(name "${ARGV2}")
  endif()
  set(destination "${RETRODRIVE_ARTIFACT_DIRECTORY}/${directory}")
  add_custom_command(OUTPUT "${destination}/${name}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${destination}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${source}" "${destination}/${name}"
    DEPENDS "${source}" VERBATIM)
  set(runtime_outputs ${runtime_outputs} "${destination}/${name}" PARENT_SCOPE)
endfunction()
foreach(runtime IN LISTS CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
  stage_runtime_file("${runtime}" ".")
endforeach()
foreach(runtime IN ITEMS "${DXC_RUNTIME_SHARED}" "${DXIL_RUNTIME_SHARED}")
  if(runtime)
    stage_runtime_file("${runtime}" ".")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      # Stage the exact SONAME the dynamic loader requests as well as the SDK filename.
      execute_process(COMMAND "${RETRODRIVE_READELF}" -d "${runtime}" OUTPUT_VARIABLE elf_dynamic COMMAND_ERROR_IS_FATAL ANY)
      string(REGEX MATCH "SONAME[^\n]*\\[([^]]+)\\]" soname_line "${elf_dynamic}")
      set(soname "${CMAKE_MATCH_1}")
      get_filename_component(runtime_name "${runtime}" NAME)
      if(soname AND NOT soname STREQUAL runtime_name)
        stage_runtime_file("${runtime}" "." "${soname}")
      endif()
    endif()
  endif()
endforeach()
add_custom_target(runtime_resources DEPENDS ${runtime_outputs})
add_dependencies(client runtime_resources)
add_dependencies(server runtime_resources)

set(RETRODRIVE_RELEASE_NAME "" CACHE STRING "Optional archive label, e.g. retrodrive-internal-0.1-rc1")
add_custom_target(retrodrive_package
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/scripts/package_release.py"
    --root "${PROJECT_SOURCE_DIR}" --client "$<TARGET_FILE:client>" --server "$<TARGET_FILE:server>"
    --compiler "${CMAKE_CXX_COMPILER}" --system "${CMAKE_SYSTEM_NAME}" --arch "${CMAKE_SYSTEM_PROCESSOR}"
    --config "$<CONFIG>" --output "${CMAKE_BINARY_DIR}/releases/$<CONFIG>" --name "${RETRODRIVE_RELEASE_NAME}"
    --resources ${runtime_outputs} --licenses ${RETRODRIVE_LICENSES}
  DEPENDS client server runtime_resources VERBATIM)

enable_testing()
add_subdirectory(tests)
