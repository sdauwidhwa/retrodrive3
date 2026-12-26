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
# Windows names addresses with DbgHelp and the PDBs. Linux runs the system's addr2line, found on
# PATH at crash time; without binutils a trace shows addresses only. cpptrace's Linux default,
# libdwarf, is LGPL and would be linked into the game.
set(CPPTRACE_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(CPPTRACE_BUILD_TESTING OFF CACHE BOOL "" FORCE)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(CPPTRACE_GET_SYMBOLS_WITH_ADDR2LINE ON CACHE BOOL "" FORCE)
  set(CPPTRACE_ADDR2LINE_SEARCH_SYSTEM_PATH ON CACHE BOOL "" FORCE)
endif()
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
# The game derives from Jolt classes such as GroupFilter. The Itanium ABI emits a class's typeinfo
# only beside its key function inside Jolt, so Linux links need Jolt built with RTTI too.
set(CPP_RTTI_ENABLED ON CACHE BOOL "" FORCE)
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
# Jolt picks -ffp-contract by matching CMAKE_SYSTEM_PROCESSOR against ^x86, which Windows' AMD64
# misses. fast would fuse across inlined calls, and inlining differs between the Windows and Linux
# calling conventions; on fuses only within a source expression, so both builds compute the same bits.
target_compile_options(Jolt PRIVATE -ffp-contract=on)
add_library(monocypher STATIC "${monocypher_SOURCE_DIR}/src/monocypher.c" "${monocypher_SOURCE_DIR}/src/optional/monocypher-ed25519.c")
target_include_directories(monocypher PUBLIC "${monocypher_SOURCE_DIR}/src" "${monocypher_SOURCE_DIR}/src/optional")
# musl's math functions, the same bits on every platform (docs/simulation.md#deterministic-math).
file(GLOB musl_math_sources CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/src/third-party/musl/*.c")
add_library(musl_math STATIC ${musl_math_sources})
target_compile_options(musl_math PRIVATE "SHELL:-include ${PROJECT_SOURCE_DIR}/src/third-party/musl/retrodrive_musl.h" -ffp-contract=off -w)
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

# WebAssembly (docs/game_data.md#runtime): Wasmtime's official prebuilt C library, linked statically.
if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
  set(wasmtime_archive "wasmtime-v52.0.1-x86_64-windows-c-api.zip")
  set(wasmtime_sha256 "18fea985003c81a45cbd63d705d0009f53ec01675dce560dc8701db0ff020c02")
  set(wasmtime_library "lib/wasmtime.lib")
  set(wasmtime_system_libraries ws2_32 advapi32 userenv ntdll shell32 ole32 bcrypt)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(wasmtime_archive "wasmtime-v52.0.1-x86_64-linux-c-api.tar.xz")
  set(wasmtime_sha256 "a700878350b2bd6ac51396504acb7c5ef89817dd8e72f9e8a7be5888396c65e2")
  set(wasmtime_library "lib/libwasmtime.a")
  set(wasmtime_system_libraries Threads::Threads dl m)
else()
  message(FATAL_ERROR "No Wasmtime C library is pinned for ${CMAKE_SYSTEM_NAME}")
endif()
FetchContent_Declare(wasmtime
  URL "https://github.com/bytecodealliance/wasmtime/releases/download/v52.0.1/${wasmtime_archive}"
  URL_HASH SHA256=${wasmtime_sha256}
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(wasmtime)
add_library(wasmtime STATIC IMPORTED)
set_target_properties(wasmtime PROPERTIES IMPORTED_LOCATION "${wasmtime_SOURCE_DIR}/${wasmtime_library}")
target_include_directories(wasmtime INTERFACE "${wasmtime_SOURCE_DIR}/include")
target_compile_definitions(wasmtime INTERFACE LIBWASM_STATIC WASI_API_EXTERN=)
target_link_libraries(wasmtime INTERFACE ${wasmtime_system_libraries})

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

# Licenses of everything a package ships, as <name>=<file>. scripts/package_release.py copies each
# into licenses/<name>/ and fails when one is missing. The Vulkan SDK carries no DXC license, so
# DXC's comes from the commit the SDK's dxcompiler reports.
set(dxc_license_commit fe2615732899960b4077d02511810a80ccc4ffc9)
set(dxc_license_files
  "LICENSE.TXT=27a49e35d1da96eba18fba54bc882667ff0ff8c0254f16f2b6e165d605ba7df8"
  "ThirdPartyNotices.txt=19512a5d0a015ef16d167272c164da49a604614a786206212a80ad486ed0be6d")
set(RETRODRIVE_LICENSES)
foreach(file_and_hash IN LISTS dxc_license_files)
  string(REPLACE "=" ";" file_and_hash "${file_and_hash}")
  list(GET file_and_hash 0 license_file)
  list(GET file_and_hash 1 license_hash)
  set(license_path "${CMAKE_BINARY_DIR}/licenses/dxc/${license_file}")
  file(DOWNLOAD "https://raw.githubusercontent.com/microsoft/DirectXShaderCompiler/${dxc_license_commit}/${license_file}"
    "${license_path}" EXPECTED_HASH SHA256=${license_hash} TLS_VERIFY ON)
  list(APPEND RETRODRIVE_LICENSES "dxc=${license_path}")
endforeach()
list(APPEND RETRODRIVE_LICENSES
  "cgltf=${cgltf_SOURCE_DIR}/LICENSE"
  "cpptrace=${cpptrace_SOURCE_DIR}/LICENSE"
  "dr_libs=${dr_libs_SOURCE_DIR}/LICENSE"
  "fmt=${fmt_SOURCE_DIR}/LICENSE"
  "glfw=${glfw_SOURCE_DIR}/LICENSE.md"
  "glm=${glm_SOURCE_DIR}/copying.txt"
  "jolt_physics=${joltphysics_SOURCE_DIR}/LICENSE"
  "kissfft=${kissfft_SOURCE_DIR}/COPYING"
  "kissfft=${kissfft_SOURCE_DIR}/LICENSES/BSD-3-Clause"
  "llvm=${PROJECT_SOURCE_DIR}/llvm-reflection/LICENSE.TXT"
  "monocypher=${monocypher_SOURCE_DIR}/LICENCE.md"
  "musl=${PROJECT_SOURCE_DIR}/src/third-party/musl/COPYRIGHT"
  "rtaudio=${rtaudio_SOURCE_DIR}/LICENSE"
  "stb=${stb_SOURCE_DIR}/LICENSE"
  "vulkan_memory_allocator=${vulkanmemoryallocator_SOURCE_DIR}/LICENSE.txt"
  "wasmtime=${wasmtime_SOURCE_DIR}/LICENSE")
