cmake_minimum_required(VERSION 3.24)
project(retrodrive LANGUAGES CXX)



# C++ settings
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)




# dependencies
include(FetchContent)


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

# Bullet3
set(BUILD_BULLET2_DEMOS OFF CACHE BOOL "" FORCE)
set(BUILD_CPU_DEMOS OFF CACHE BOOL "" FORCE)
set(BUILD_OPENGL3_DEMOS OFF CACHE BOOL "" FORCE)
set(BUILD_BULLET3 OFF CACHE BOOL "" FORCE)
set(BUILD_UNIT_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_EXTRAS OFF CACHE BOOL "" FORCE)
set(BUILD_PYBULLET_MODULE OFF CACHE BOOL "" FORCE)
set(BULLET2_MULTITHREADING OFF CACHE BOOL "" FORCE)
set(USE_GRAPHICAL_BENCHMARK OFF CACHE BOOL "" FORCE)
set(INSTALL_LIBS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  bullet3
  GIT_REPOSITORY https://github.com/bulletphysics/bullet3.git
  GIT_TAG        3.25
  GIT_SHALLOW    TRUE
)
# bullet3's own CMakeLists.txt declares a cmake_minimum_required() predating CMake's later
# minimum-version floor; this tells CMake to tolerate that instead of hard-erroring.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)

FetchContent_MakeAvailable(
  glfw
  glm
  fmt
  cpptrace
  stb
  cgltf
  bullet3
)
add_library(stb_headers INTERFACE)
target_include_directories(stb_headers INTERFACE "${stb_SOURCE_DIR}")

add_library(cgltf_headers INTERFACE)
target_include_directories(cgltf_headers INTERFACE "${cgltf_SOURCE_DIR}")

add_library(bullet3_headers INTERFACE)
target_include_directories(bullet3_headers INTERFACE "${bullet3_SOURCE_DIR}/src")

# Vulkan remains a system dependency. RetroDrive deliberately targets 1.4.
find_package(Vulkan 1.4 REQUIRED)



# Helpers
function(require_found var_name error_message)
  if(NOT DEFINED ${var_name} OR NOT ${var_name})
    message(FATAL_ERROR "${error_message}")
  endif()
endfunction()

function(target_sources_search target)
  file(GLOB_RECURSE matched_sources CONFIGURE_DEPENDS ${ARGN})
  if(matched_sources)
    target_sources(${target} PRIVATE ${matched_sources})
  endif()
endfunction()


# Terrain persistence build tag — no backward compatibility: a save's stored tag must exactly
# match this build's tag or loading is refused outright (see terrain_persistence.cpp). Computed
# from the collective content hash of every source file that affects the on-disk format or the
# deterministic-regeneration contract it depends on (generation algorithm, edit semantics,
# coordinate math, the persistence code itself) — editing any of them invalidates old saves
# automatically, with no manually-maintained version number to remember to bump.
set(TERRAIN_FORMAT_SOURCES
  src/engine/world/terrain_types.hpp
  src/engine/world/terrain_coord.hpp
  src/engine/world/terrain_noise.hpp
  src/engine/world/terrain_topology.hpp
  src/engine/world/terrain_topology.cpp
  src/engine/world/terrain_generation.hpp
  src/engine/world/terrain_generation.cpp
  src/engine/world/terrain_edit.hpp
  src/engine/world/terrain_edit.cpp
  src/engine/world/terrain_persistence.hpp
  src/engine/world/terrain_persistence.cpp
)
set(TERRAIN_FORMAT_HASH_INPUT "")
foreach(source_file ${TERRAIN_FORMAT_SOURCES})
  file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/${source_file}" source_file_hash)
  string(APPEND TERRAIN_FORMAT_HASH_INPUT "${source_file_hash}")
endforeach()
string(SHA256 TERRAIN_BUILD_TAG_SHA256 "${TERRAIN_FORMAT_HASH_INPUT}")
string(SUBSTRING "${TERRAIN_BUILD_TAG_SHA256}" 0 16 TERRAIN_BUILD_TAG_HEX16)
# Re-run configure whenever any of those files change, so the generated tag never goes stale.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${TERRAIN_FORMAT_SOURCES})
configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/world/terrain_build_tag.hpp.in"
  "${CMAKE_CURRENT_BINARY_DIR}/generated/engine/world/terrain_build_tag.hpp"
  @ONLY
)


# Executable
add_executable(client)
target_sources_search(client "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
target_include_directories(client PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src "${CMAKE_CURRENT_BINARY_DIR}/generated")

find_package(Threads REQUIRED)
target_link_libraries(client PRIVATE Vulkan::Vulkan glfw glm::glm fmt::fmt cpptrace::cpptrace stb_headers cgltf_headers bullet3_headers BulletDynamics BulletCollision LinearMath Threads::Threads)
target_compile_definitions(client PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_FORCE_RADIANS)
target_precompile_headers(client PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/pch.hpp")

include(CTest)
if(BUILD_TESTING)
  add_executable(large_world_tests
    tests/large_world_tests.cpp
  )
  target_include_directories(large_world_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_link_libraries(large_world_tests PRIVATE glm::glm bullet3_headers BulletDynamics BulletCollision LinearMath)
  target_compile_definitions(large_world_tests PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_FORCE_RADIANS)
  add_test(NAME large_world COMMAND large_world_tests)

  add_executable(terrain_tests
    tests/terrain_tests.cpp
    src/engine/world/terrain_generation.cpp
    src/engine/world/terrain_topology.cpp
    src/engine/world/terrain_mesher.cpp
    src/engine/world/terrain_edit.cpp
    src/engine/world/terrain_persistence.cpp
    src/engine/log/log_sink.cpp
  )
  target_include_directories(terrain_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src "${CMAKE_CURRENT_BINARY_DIR}/generated")
  target_link_libraries(terrain_tests PRIVATE glm::glm fmt::fmt bullet3_headers BulletDynamics BulletCollision LinearMath)
  target_compile_definitions(terrain_tests PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_FORCE_RADIANS)
  add_test(NAME terrain COMMAND terrain_tests)
endif()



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
target_include_directories(client PRIVATE "${DXC_INCLUDE_DIR}")
target_link_libraries(client PRIVATE "${DXC_LIBRARY}")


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


# Shader copy
set(CLIENT_SHADER_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/graphics/shaders")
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

add_custom_command(TARGET client POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${DXC_RUNTIME_SHARED}"
    "$<TARGET_FILE_DIR:client>"
  VERBATIM
)

if(DXIL_RUNTIME_SHARED)
  add_custom_command(TARGET client POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${DXIL_RUNTIME_SHARED}"
      "$<TARGET_FILE_DIR:client>"
    VERBATIM
  )
endif()

if(UNIX AND NOT APPLE)
  set_target_properties(client PROPERTIES
    BUILD_RPATH "\$ORIGIN"
    INSTALL_RPATH "\$ORIGIN"
  )
endif()
