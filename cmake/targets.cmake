# Standard CMake compiler/dependency wiring. Python supplies all project source/include lists
# and profile capabilities; no source classification or identity calculation happens here.
# musl's math functions, the same bits on every platform (docs/simulation.md#deterministic-math).
file(GLOB musl_math_sources CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/src/third-party/musl/*.c")
add_library(musl_math STATIC ${musl_math_sources})
target_compile_options(musl_math PRIVATE "SHELL:-include ${PROJECT_SOURCE_DIR}/src/third-party/musl/retrodrive_musl.h" -ffp-contract=off -w)

function(retrodrive_add_executable target)
  set(target_sources ${RETRODRIVE_SOURCES_${target}})
  list(FILTER target_sources EXCLUDE REGEX "/target-client/audio/.*\\.cpp$")
  add_executable(${target} ${target_sources})
  add_dependencies(${target} retrodrive_build_identity)
  set(has_client ${RETRODRIVE_CLIENT_${target}})
  target_include_directories(${target} PRIVATE ${RETRODRIVE_INCLUDES_${target}})
  target_compile_definitions(${target} PRIVATE
    RETRODRIVE_CLIENT=${has_client}
    GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_FORCE_RADIANS)
  target_precompile_headers(${target} PRIVATE "${PROJECT_SOURCE_DIR}/src/pch.hpp")
  target_link_libraries(${target} PRIVATE glm::glm fmt::fmt cpptrace::cpptrace Jolt monocypher musl_math wasmtime Threads::Threads)
  if(WIN32)
    target_link_libraries(${target} PRIVATE ws2_32)
    # Merged into the embedded manifest: the UTF-8 code page.
    target_sources(${target} PRIVATE "${PROJECT_SOURCE_DIR}/src/target-runtime/windows/retrodrive.manifest")
  endif()
  if(has_client)
    target_link_libraries(${target} PRIVATE retrodrive_audio)
    target_link_libraries(${target} PRIVATE Vulkan::Vulkan GPUOpen::VulkanMemoryAllocator glfw stb_headers cgltf_headers "${DXC_LIBRARY}")
    if(WIN32)
      target_link_libraries(${target} PRIVATE imm32)
    endif()
    target_include_directories(${target} PRIVATE "${DXC_INCLUDE_DIR}")
    if(UNIX AND NOT APPLE)
      set_target_properties(${target} PROPERTIES BUILD_WITH_INSTALL_RPATH YES INSTALL_RPATH "$ORIGIN")
    endif()
  endif()
endfunction()

# Compiles one C++ source into a WebAssembly module with the reflection compiler's wasm32 target.
function(retrodrive_add_webassembly_module target output source)
  add_custom_command(OUTPUT "${output}"
    COMMAND "${CMAKE_CXX_COMPILER}" --target=wasm32 -std=c++23 -O2 -nostdlib -fno-exceptions -fno-rtti
      -Wl,--no-entry -Wl,--strip-all -o "${output}" "${source}"
    DEPENDS "${source}" VERBATIM)
  add_custom_target(${target} DEPENDS "${output}")
endfunction()
