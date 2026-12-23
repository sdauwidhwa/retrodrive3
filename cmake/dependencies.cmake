include(FetchContent)

find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
find_package(Threads REQUIRED)

# Link fetched libraries statically so release packages need only the staged runtime libraries.
set(BUILD_SHARED_LIBS OFF)
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
set(JPH_BUILD_SHARED_LIBS OFF)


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

# Vulkan Memory Allocator: buffers are sub-allocated from large memory blocks.
FetchContent_Declare(
  VulkanMemoryAllocator
  GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git
  GIT_TAG        v3.5.0
  GIT_SHALLOW    TRUE
)

# Monocypher: Ed25519 signatures for player identity, from its optional standard Ed25519 file
# (the core library's EdDSA uses BLAKE2b). Upstream has no CMake build.
FetchContent_Declare(
  monocypher
  GIT_REPOSITORY https://github.com/LoupVaillant/Monocypher.git
  GIT_TAG        4.0.2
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

# Audio
set(RTAUDIO_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(KISSFFT_STATIC ON CACHE BOOL "" FORCE)
set(KISSFFT_TEST OFF CACHE BOOL "" FORCE)
set(KISSFFT_TOOLS OFF CACHE BOOL "" FORCE)
set(KISSFFT_PKGCONFIG OFF CACHE BOOL "" FORCE)
set(KISSFFT_DATATYPE float CACHE STRING "" FORCE)
FetchContent_Declare(rtaudio
  GIT_REPOSITORY https://github.com/thestk/rtaudio.git
  GIT_TAG b4f04903312e0e0efffbe77655172e0f060dc085)
FetchContent_Declare(kissfft
  GIT_REPOSITORY https://github.com/mborgerding/kissfft.git
  GIT_TAG 8f47a67f595a6641c566087bf5277034be64f24d)
FetchContent_Declare(dr_libs
  GIT_REPOSITORY https://github.com/mackron/dr_libs.git
  GIT_TAG e381981afa52800b9a3864df548353ff67252fbc)

# GLFW skips its uninstall target if RtAudio has already registered one.
FetchContent_MakeAvailable(rtaudio kissfft dr_libs glm fmt cpptrace JoltPhysics glfw stb cgltf VulkanMemoryAllocator monocypher)
add_library(monocypher STATIC "${monocypher_SOURCE_DIR}/src/monocypher.c" "${monocypher_SOURCE_DIR}/src/optional/monocypher-ed25519.c")
target_include_directories(monocypher PUBLIC "${monocypher_SOURCE_DIR}/src" "${monocypher_SOURCE_DIR}/src/optional")
add_library(stb_headers INTERFACE)
target_include_directories(stb_headers INTERFACE "${stb_SOURCE_DIR}")
add_library(cgltf_headers INTERFACE)
target_include_directories(cgltf_headers INTERFACE "${cgltf_SOURCE_DIR}")
add_library(retrodrive_audio STATIC
  ${PROJECT_SOURCE_DIR}/src/target-client/audio/audio.cpp
  ${PROJECT_SOURCE_DIR}/src/target-client/audio/effects.cpp)
target_compile_features(retrodrive_audio PUBLIC cxx_std_20)
target_include_directories(retrodrive_audio PUBLIC ${PROJECT_SOURCE_DIR}/src/target-client
  PRIVATE ${dr_libs_SOURCE_DIR} ${rtaudio_SOURCE_DIR})
target_link_libraries(retrodrive_audio PRIVATE rtaudio kissfft::kissfft)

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
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_program(RETRODRIVE_READELF NAMES llvm-readelf readelf REQUIRED)
  endif()
  find_library(DXIL_LIBRARY NAMES dxil libdxil)
  if(DXIL_LIBRARY)
    get_filename_component(DXIL_RUNTIME_SHARED "${DXIL_LIBRARY}" REALPATH)
  endif()
endif()

# Find the Windows redistributable DLLs for release staging.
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
endif()
