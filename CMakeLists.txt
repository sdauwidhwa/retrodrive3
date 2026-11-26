cmake_minimum_required(VERSION 3.24)
project(retrodrive LANGUAGES C CXX)

option(RETRODRIVE_AUDIO_ONLY "Build audio tools without the reflection compiler or graphics SDK" OFF)
if(NOT RETRODRIVE_AUDIO_ONLY)
  # Each game build tree and configuration owns its binaries and runtime resources.
  set(RETRODRIVE_ARTIFACT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/artifacts/$<CONFIG>")
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${RETRODRIVE_ARTIFACT_DIRECTORY}")
  set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${RETRODRIVE_ARTIFACT_DIRECTORY}")
  set(CMAKE_PDB_OUTPUT_DIRECTORY "${RETRODRIVE_ARTIFACT_DIRECTORY}")
endif()
include(cmake/audio.cmake)
if(RETRODRIVE_AUDIO_ONLY)
  return()
endif()



# C++ settings
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)




# dependencies
include(FetchContent)

find_package(Threads REQUIRED)


# GLFW
FetchContent_Declare(
  glfw
  GIT_REPOSITORY https://github.com/glfw/glfw.git
  GIT_TAG        3.3.9
)
# Disable unnecessary GLFW stuff
set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)

# GLM
FetchContent_Declare(
  glm
  GIT_REPOSITORY https://github.com/g-truc/glm.git
  GIT_TAG        1.0.3
)

# fmt
set(FMT_DOC OFF CACHE BOOL "" FORCE)
set(FMT_TEST OFF CACHE BOOL "" FORCE)
set(FMT_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  fmt
  GIT_REPOSITORY https://github.com/fmtlib/fmt.git
  GIT_TAG        11.1.4
  GIT_SHALLOW    TRUE
)

# cpptrace
# Keep this static so Windows builds do not need a matching cpptrace DLL beside the client.
# cpptrace selects DbgHelp/PDB support on Windows and DWARF support on Linux automatically.
# Debug and RelWithDebInfo builds therefore include source locations; a Release build without
# debug information still produces a useful best-effort trace containing addresses and any
# symbols retained in the binary.
set(CPPTRACE_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(CPPTRACE_BUILD_TESTING OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  cpptrace
  GIT_REPOSITORY https://github.com/jeremy-rifkin/cpptrace.git
  GIT_TAG        v1.0.4
  GIT_SHALLOW    TRUE
)

# stb
# Keep the tested revision fixed; a moving branch makes routine configure fetch from GitHub.
FetchContent_Declare(
  stb
  GIT_REPOSITORY https://github.com/nothings/stb.git
  GIT_TAG        9600522de53973336fa033a289858a4354cbb04c
)

# cgltf
FetchContent_Declare(
  cgltf
  GIT_REPOSITORY https://github.com/jkuhlmann/cgltf.git
  GIT_TAG        v1.15
  GIT_SHALLOW    TRUE
)

# Jolt Physics
# OVERRIDE_CXX_FLAGS defaults ON and otherwise clobbers this project's own
# CMAKE_CXX_FLAGS_DEBUG/RELEASE (a documented Jolt CMake integration gotcha) -- disabled so Jolt
# only affects its own target's compile options.
set(OVERRIDE_CXX_FLAGS OFF CACHE BOOL "" FORCE)
set(DOUBLE_PRECISION OFF CACHE BOOL "" FORCE)
set(INTERPROCEDURAL_OPTIMIZATION OFF CACHE BOOL "" FORCE)
# RetroDrive uses Jolt's CPU rigid-body library, not its optional compute/hair backends. Leaving
# these enabled makes Jolt attach generated DXIL/SPIR-V/Metal shader outputs to the library target;
# in a FetchContent sub-build their relative include path is wrong and, more importantly, none of
# that renderer-side work is needed by this client.
set(JPH_USE_DX12 OFF CACHE BOOL "" FORCE)
set(JPH_USE_VK OFF CACHE BOOL "" FORCE)
set(JPH_USE_MTL OFF CACHE BOOL "" FORCE)
set(JPH_USE_CPU_COMPUTE OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  JoltPhysics
  GIT_REPOSITORY https://github.com/jrouwe/JoltPhysics.git
  GIT_TAG        v5.6.0
  GIT_SHALLOW    TRUE
  SOURCE_SUBDIR  Build
)

FetchContent_MakeAvailable(glm fmt cpptrace JoltPhysics)
FetchContent_MakeAvailable(glfw stb cgltf)
add_library(stb_headers INTERFACE)
target_include_directories(stb_headers INTERFACE "${stb_SOURCE_DIR}")
add_library(cgltf_headers INTERFACE)
target_include_directories(cgltf_headers INTERFACE "${cgltf_SOURCE_DIR}")
find_package(Vulkan 1.4 REQUIRED)

# Helpers
function(require_found var_name error_message)
  if(NOT DEFINED ${var_name} OR NOT ${var_name})
    message(FATAL_ERROR "${error_message}")
  endif()
endfunction()

find_path(DXC_INCLUDE_DIR
  NAMES dxc/dxcapi.h dxcapi.h
  HINTS "$ENV{VULKAN_SDK}/Include"
)
require_found(DXC_INCLUDE_DIR "DXC headers not found")
find_library(DXC_LIBRARY
  NAMES dxcompiler libdxcompiler
  HINTS "$ENV{VULKAN_SDK}/Lib"
)
require_found(DXC_LIBRARY "DXC library not found")


# Copy DXC runtime
if(WIN32)
  get_filename_component(DXC_LIBRARY_DIR "${DXC_LIBRARY}" DIRECTORY)
  find_file(DXC_RUNTIME_SHARED
    NAMES dxcompiler.dll
    HINTS
      "${DXC_LIBRARY_DIR}"
      "${DXC_LIBRARY_DIR}/../bin"
      "$ENV{VULKAN_SDK}/Bin"
  )
  require_found(DXC_RUNTIME_SHARED "DXC runtime DLL not found")
  find_file(DXIL_RUNTIME_SHARED
    NAMES dxil.dll
    HINTS
      "${DXC_LIBRARY_DIR}"
      "${DXC_LIBRARY_DIR}/../bin"
      "$ENV{VULKAN_SDK}/Bin"
  )
else()
  get_filename_component(DXC_RUNTIME_SHARED "${DXC_LIBRARY}" REALPATH)
  find_library(DXIL_LIBRARY NAMES dxil libdxil)
  if(DXIL_LIBRARY)
    get_filename_component(DXIL_RUNTIME_SHARED "${DXIL_LIBRARY}" REALPATH)
  endif()
endif()


include(cmake/project.cmake)
include(cmake/targets.cmake)

retrodrive_add_executable(server)
enable_testing()
retrodrive_add_executable(retrodrive_tests)
add_test(NAME path_source_selection
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/build/test_project.py"
    --cmake "${CMAKE_COMMAND}" --compiler "${CMAKE_CXX_COMPILER}" --make-program "${CMAKE_MAKE_PROGRAM}")
set_tests_properties(path_source_selection PROPERTIES TIMEOUT 120)
function(retrodrive_add_check name target mode)
  add_test(NAME ${name} COMMAND ${target} ${mode}
    --path-logs "${PROJECT_SOURCE_DIR}/logs/tests"
    --output-directory "${RETRODRIVE_ARTIFACT_DIRECTORY}/test-output/${name}")
endfunction()
retrodrive_add_check(session_commands_and_jobs retrodrive_tests --session)
retrodrive_add_check(profiler_capture retrodrive_tests --profiler)
retrodrive_add_check(shared_launch_arguments retrodrive_tests --launch)
retrodrive_add_check(authoritative_terrain_network retrodrive_tests --network)
retrodrive_add_check(authoritative_vessel_physics retrodrive_tests --vessels)
retrodrive_add_check(terrain_checkpoint_compatibility retrodrive_tests --terrain-checkpoint)
set_tests_properties(terrain_checkpoint_compatibility PROPERTIES TIMEOUT 30)
set_tests_properties(authoritative_vessel_physics PROPERTIES TIMEOUT 60)
set_tests_properties(authoritative_terrain_network PROPERTIES TIMEOUT 90)
set_tests_properties(session_commands_and_jobs profiler_capture shared_launch_arguments PROPERTIES TIMEOUT 30)
retrodrive_add_executable(client)
retrodrive_add_executable(retrodrive_client_tests)
retrodrive_add_check(native_profiler_timeline retrodrive_client_tests --timeline)
retrodrive_add_check(client_vessel_presentation retrodrive_client_tests --vessel-presentation)
set_tests_properties(client_vessel_presentation PROPERTIES TIMEOUT 30)
set_tests_properties(native_profiler_timeline PROPERTIES TIMEOUT 30)
if(Python3_Interpreter_FOUND)
  add_test(NAME client_server_launch_parity
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/launch_parity.py" --artifacts-directory "${RETRODRIVE_ARTIFACT_DIRECTORY}")
  set_tests_properties(client_server_launch_parity PROPERTIES TIMEOUT 120)
  add_test(NAME single_client_host_process
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/network_process_smoke.py" --artifacts-directory "${RETRODRIVE_ARTIFACT_DIRECTORY}")
  set_tests_properties(single_client_host_process PROPERTIES TIMEOUT 60)
endif()
set(shader_dir "${PROJECT_SOURCE_DIR}/src/target-client/graphics/shaders")
file(GLOB shader_files CONFIGURE_DEPENDS "${shader_dir}/*.hlsl")
set(font "${PROJECT_SOURCE_DIR}/assets/Unifont_Full_Map.png")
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
foreach(shader IN LISTS shader_files)
  stage_runtime_file("${shader}" shaders)
endforeach()
stage_runtime_file("${font}" assets)
if(WIN32 AND (MSVC OR CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC"))
  set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
  include(InstallRequiredSystemLibraries)
  # clang++ in GNU driver mode targets the MSVC ABI but CMake may not set MSVC.
  if(NOT CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
    foreach(vs_version IN ITEMS 17 16)
      cmake_host_system_information(RESULT vs_dir QUERY VS_${vs_version}_DIR)
      if(IS_DIRECTORY "${vs_dir}")
        file(GLOB crt_dirs LIST_DIRECTORIES TRUE "${vs_dir}/VC/Redist/MSVC/*/${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}/Microsoft.VC*.CRT")
        list(SORT crt_dirs COMPARE NATURAL ORDER DESCENDING)
        if(crt_dirs)
          list(GET crt_dirs 0 crt_dir)
          file(GLOB CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS "${crt_dir}/*.dll")
          break()
        endif()
      endif()
    endforeach()
  endif()
  foreach(runtime IN LISTS CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
    stage_runtime_file("${runtime}" ".")
  endforeach()
endif()
foreach(runtime IN ITEMS "${DXC_RUNTIME_SHARED}" "${DXIL_RUNTIME_SHARED}")
  if(runtime)
    stage_runtime_file("${runtime}" ".")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      # Stage the exact SONAME the dynamic loader requests as well as the SDK filename.
      find_program(RETRODRIVE_READELF NAMES llvm-readelf readelf REQUIRED)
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
add_custom_target(client_resources DEPENDS ${runtime_outputs})
add_dependencies(client client_resources)
add_dependencies(retrodrive_client_tests client_resources)

set(RETRODRIVE_RELEASE_NAME "" CACHE STRING "Optional archive label, e.g. retrodrive-internal-0.1-rc1")
add_custom_target(retrodrive_package
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/build/package_release.py"
    --root "${PROJECT_SOURCE_DIR}" --client "$<TARGET_FILE:client>" --server "$<TARGET_FILE:server>"
    --compiler "${CMAKE_CXX_COMPILER}" --system "${CMAKE_SYSTEM_NAME}" --arch "${CMAKE_SYSTEM_PROCESSOR}"
    --config "$<CONFIG>" --output "${CMAKE_BINARY_DIR}/releases/$<CONFIG>" --name "${RETRODRIVE_RELEASE_NAME}"
    --resources "$<TARGET_FILE:audio_demo>" ${runtime_outputs}
  DEPENDS client server audio_demo client_resources VERBATIM)

get_property(project_tests DIRECTORY PROPERTY TESTS)
set_tests_properties(${project_tests} PROPERTIES WORKING_DIRECTORY "${RETRODRIVE_ARTIFACT_DIRECTORY}")
