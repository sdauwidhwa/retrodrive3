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

FetchContent_MakeAvailable(
  glfw
  glm
  fmt
  cpptrace
  stb
  cgltf
  JoltPhysics
)
add_library(stb_headers INTERFACE)
target_include_directories(stb_headers INTERFACE "${stb_SOURCE_DIR}")

add_library(cgltf_headers INTERFACE)
target_include_directories(cgltf_headers INTERFACE "${cgltf_SOURCE_DIR}")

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




# Executable
add_executable(client)
set(RETRODRIVE_TERRAIN_CHUNK_CELLS "32" CACHE STRING "Terrain chunk cells per axis (16 or 32)")
set_property(CACHE RETRODRIVE_TERRAIN_CHUNK_CELLS PROPERTY STRINGS 16 32)
if(NOT RETRODRIVE_TERRAIN_CHUNK_CELLS MATCHES "^(16|32)$")
  message(FATAL_ERROR "RETRODRIVE_TERRAIN_CHUNK_CELLS must be 16 or 32")
endif()
target_compile_definitions(client PRIVATE RETRODRIVE_TERRAIN_CHUNK_CELLS=${RETRODRIVE_TERRAIN_CHUNK_CELLS})
target_sources_search(client "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
target_include_directories(client PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src "${CMAKE_CURRENT_BINARY_DIR}/generated")

find_package(Threads REQUIRED)
target_link_libraries(client PRIVATE Vulkan::Vulkan glfw glm::glm fmt::fmt cpptrace::cpptrace stb_headers cgltf_headers Jolt Threads::Threads)
target_compile_definitions(client PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_FORCE_RADIANS)
target_precompile_headers(client PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/pch.hpp")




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
