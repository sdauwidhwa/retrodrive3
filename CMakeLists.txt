cmake_minimum_required(VERSION 3.24)
project(retrodrive LANGUAGES CXX)



# C++ settings
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)




# dependencies
include(FetchContent)
option(RETRODRIVE_BUILD_CLIENT "Build the combined gameplay/client executable" ON)
option(RETRODRIVE_BUILD_SERVER "Build the dedicated headless executable" ON)
option(RETRODRIVE_BUILD_TESTS "Build test executables from tagged sources" ON)
if(DEFINED RETRODRIVE_TERRAIN_CHUNK_CELLS AND NOT RETRODRIVE_TERRAIN_CHUNK_CELLS STREQUAL "32")
  message(FATAL_ERROR "Chunk size is fixed at 32 cells. Remove the obsolete RETRODRIVE_TERRAIN_CHUNK_CELLS option and configure again.")
endif()
unset(RETRODRIVE_TERRAIN_CHUNK_CELLS CACHE)
set(RETRODRIVE_WORLD_CHUNK_CELLS 32)

# All runnable products share one location and working directory. CMake state stays in build/cmake.
set(RETRODRIVE_ARTIFACT_DIRECTORY "${PROJECT_SOURCE_DIR}/build/artifacts")
file(MAKE_DIRECTORY "${RETRODRIVE_ARTIFACT_DIRECTORY}")
# A generator expression prevents multi-config generators from appending Debug/Release folders.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "$<1:${RETRODRIVE_ARTIFACT_DIRECTORY}>")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "$<1:${RETRODRIVE_ARTIFACT_DIRECTORY}>")
set(CMAKE_PDB_OUTPUT_DIRECTORY "$<1:${RETRODRIVE_ARTIFACT_DIRECTORY}>")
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
FetchContent_Declare(
  stb
  GIT_REPOSITORY https://github.com/nothings/stb.git
  GIT_TAG        master
  GIT_SHALLOW    TRUE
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
if(RETRODRIVE_BUILD_CLIENT)
  FetchContent_MakeAvailable(glfw stb cgltf)
  add_library(stb_headers INTERFACE)
  target_include_directories(stb_headers INTERFACE "${stb_SOURCE_DIR}")
  add_library(cgltf_headers INTERFACE)
  target_include_directories(cgltf_headers INTERFACE "${cgltf_SOURCE_DIR}")
  find_package(Vulkan 1.4 REQUIRED)
endif()

# Helpers
function(require_found var_name error_message)
  if(NOT DEFINED ${var_name} OR NOT ${var_name})
    message(FATAL_ERROR "${error_message}")
  endif()
endfunction()

if(RETRODRIVE_BUILD_CLIENT)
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


endif()

include(cmake/source_tags.cmake)

# A platform/target-independent content ID. Normalize line endings so the same checkout can
# interoperate across Windows/Linux; include the common chunk layout and all production sources.
file(GLOB_RECURSE identity_files CONFIGURE_DEPENDS
  "${PROJECT_SOURCE_DIR}/src/*.cpp" "${PROJECT_SOURCE_DIR}/src/*.hpp"
  "${PROJECT_SOURCE_DIR}/src/*.inc" "${PROJECT_SOURCE_DIR}/src/*.hlsl"
  "${PROJECT_SOURCE_DIR}/cmake/*.cmake" "${PROJECT_SOURCE_DIR}/cmake/*.in")
list(APPEND identity_files "${PROJECT_SOURCE_DIR}/CMakeLists.txt")
list(SORT identity_files)
set(identity_content "retrodrive-world-v1\nchunk_cells=${RETRODRIVE_WORLD_CHUNK_CELLS}\n")
foreach(path IN LISTS identity_files)
  file(RELATIVE_PATH relative "${PROJECT_SOURCE_DIR}" "${path}")
  file(READ "${path}" content)
  string(REPLACE "\r\n" "\n" content "${content}")
  string(SHA256 digest "${content}")
  string(APPEND identity_content "${relative}:${digest}\n")
endforeach()
string(SHA256 RETRODRIVE_CONTENT_BUILD_ID "${identity_content}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${identity_files})
file(MAKE_DIRECTORY "${PROJECT_BINARY_DIR}/generated")
configure_file(cmake/build_identity.hpp.in "${PROJECT_BINARY_DIR}/generated/build_identity.hpp" @ONLY)
message(STATUS "RetroDrive build ID: ${RETRODRIVE_CONTENT_BUILD_ID}")

# Every translation unit must be assigned tags. Entry points are selected explicitly.
file(GLOB_RECURSE project_sources CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/src/*.cpp" "${PROJECT_SOURCE_DIR}/tests/*.cpp")
foreach(path IN LISTS project_sources)
  get_source_file_property(tags "${path}" RETRODRIVE_TAGS)
  if(NOT tags)
    message(FATAL_ERROR "Untagged source: ${path}; add it to cmake/source_tags.cmake")
  endif()
endforeach()
if(RETRODRIVE_BUILD_SERVER)
  retrodrive_add_executable(server TAGS shared server ENTRY src/main.cpp)
endif()
if(RETRODRIVE_BUILD_TESTS)
  enable_testing()
  retrodrive_add_executable(retrodrive_tests TAGS shared server TESTS ENTRY tests/test_main.cpp)
  function(retrodrive_add_check name target mode)
    add_test(NAME ${name} COMMAND ${target} ${mode}
      --path-logs "${PROJECT_SOURCE_DIR}/logs/tests"
      --output-directory "${RETRODRIVE_ARTIFACT_DIRECTORY}/test-output/${name}")
  endfunction()
  retrodrive_add_check(session_commands_and_jobs retrodrive_tests --session)
  retrodrive_add_check(profiler_capture retrodrive_tests --profiler)
  retrodrive_add_check(shared_launch_arguments retrodrive_tests --launch)
  retrodrive_add_check(authoritative_terrain_network retrodrive_tests --network)
  set_tests_properties(authoritative_terrain_network PROPERTIES TIMEOUT 90)
  set_tests_properties(session_commands_and_jobs profiler_capture shared_launch_arguments PROPERTIES TIMEOUT 30)
endif()
if(RETRODRIVE_BUILD_CLIENT)
  retrodrive_add_executable(client TAGS shared server client ENTRY src/main.cpp)
  if(RETRODRIVE_BUILD_TESTS)
    retrodrive_add_executable(retrodrive_client_tests TAGS shared server client TESTS ENTRY tests/test_main.cpp)
    retrodrive_add_check(native_profiler_timeline retrodrive_client_tests --timeline)
    set_tests_properties(native_profiler_timeline PROPERTIES TIMEOUT 30)
    if(RETRODRIVE_BUILD_SERVER)
      find_package(Python3 COMPONENTS Interpreter QUIET)
      if(Python3_Interpreter_FOUND)
        add_test(NAME client_server_launch_parity
          COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/launch_parity.py" --artifacts-directory "${RETRODRIVE_ARTIFACT_DIRECTORY}")
        set_tests_properties(client_server_launch_parity PROPERTIES TIMEOUT 120)
        add_test(NAME single_client_host_process
          COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/network_process_smoke.py" --artifacts-directory "${RETRODRIVE_ARTIFACT_DIRECTORY}")
        set_tests_properties(single_client_host_process PROPERTIES TIMEOUT 60)
      endif()
    endif()
  endif()
  # Shader copy
  set(CLIENT_SHADER_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/graphics/shaders")
  file(GLOB_RECURSE CLIENT_SHADER_FILES CONFIGURE_DEPENDS "${CLIENT_SHADER_SOURCE_DIR}/*")
  set(CLIENT_SHADER_COPY_STAMP "${CMAKE_CURRENT_BINARY_DIR}/client_shaders.stamp")
  add_custom_command(
    OUTPUT "${CLIENT_SHADER_COPY_STAMP}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:client>/shaders"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
      "${CLIENT_SHADER_SOURCE_DIR}"
      "$<TARGET_FILE_DIR:client>/shaders"
    COMMAND ${CMAKE_COMMAND} -E touch "${CLIENT_SHADER_COPY_STAMP}"
    DEPENDS ${CLIENT_SHADER_FILES}
    VERBATIM
  )
  add_custom_target(client_shaders DEPENDS "${CLIENT_SHADER_COPY_STAMP}")
  add_dependencies(client client_shaders)

endif()

if(RETRODRIVE_BUILD_TESTS)
  get_property(project_tests DIRECTORY PROPERTY TESTS)
  set_tests_properties(${project_tests} PROPERTIES WORKING_DIRECTORY "${RETRODRIVE_ARTIFACT_DIRECTORY}")
endif()
